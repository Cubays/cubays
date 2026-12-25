// Offline selftest for the update check's pure part (update_logic.h): mod.json "repo" / "minCubays", GitHub release
// parsing and asset picking, the rate-limit answer, changelog slicing (en / zh-CN), the .sha256 file format and digests,
// the state file and the frequency rule, and the update settings: the Fixes only target, mirror addresses and their order,
// the version list with its disabled entries, downgrade detection, the mirror rules (which answer counts, what may be kept, asset
// hosts), the per-mod automatic install decision and the install popup text. No network.
#include <windows.h>
#include <cstdio>
#include <map>
#include <string>
#include "changelog_logic.h"
#include "json.h"
#include "update_logic.h"

using namespace cucu;
using namespace cucu::update;

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* expr, int line)
{
    ++g_checks;
    if (!cond) {
        ++g_failed;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

json::Value parsed(const std::string& text)
{
    json::Value v;
    std::string err;
    json::parse(text, v, err);
    return v;
}

const char kEn[] =
    "English | [\xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87](CHANGELOG.zh-CN.md)\n"
    "\n"
    "# Changelog\n"
    "\n"
    "## Unreleased\n"
    "\n"
    "### Added\n"
    "- Not out yet\n"
    "\n"
    "## 1.1.0 - 2026-12-20\n"
    "\n"
    "### Added\n"
    "- Future entry above latest\n"
    "\n"
    "## 1.0.0 - 2026-12-15\n"
    "\n"
    "### Added\n"
    "- Update check\n"
    "\n"
    "```\n"
    "## 0.0.1 inside a code block is no heading\n"
    "```\n"
    "\n"
    "## [0.20.0] - 2026-12-14\n"
    "\n"
    "### Changed\n"
    "- Settings page\n"
    "\n"
    "## v0.19.0 - 2026-12-14\n"
    "\n"
    "### Added\n"
    "- Text input\n"
    "\n"
    "## 0.18.2 - 2026-12-14\n"
    "\n"
    "### Fixed\n"
    "- Mods tab\n";

const char kZh[] =
    "\xEF\xBB\xBF[English](CHANGELOG.md) | \xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87\r\n"
    "\r\n"
    "# \xE6\x9B\xB4\xE6\x96\xB0\xE6\x97\xA5\xE5\xBF\x97\r\n"
    "\r\n"
    "## 1.0.0 - 2026-12-15\r\n"
    "\r\n"
    "### \xE6\x96\xB0\xE5\xA2\x9E\r\n"                                 // 新增
    "- \xE6\x9B\xB4\xE6\x96\xB0\xE6\xA3\x80\xE6\x9F\xA5\r\n"           // 更新检查
    "\r\n"
    "## 0.20.0 - 2026-12-14\r\n"
    "\r\n"
    "### \xE6\x94\xB9\xE5\x8A\xA8\r\n"                                 // 改动
    "- \xE8\xAE\xBE\xE7\xBD\xAE\xE9\xA1\xB5\r\n"                       // 设置页
    "\r\n"
    "## 0.18.2 - 2026-12-14\r\n"
    "\r\n"
    "### \xE4\xBF\xAE\xE5\xA4\x8D\r\n"
    "- Mods\r\n";

const char kRelease[] = R"({
  "url": "https://api.github.com/repos/Cubays/cubays/releases/1",
  "html_url": "https://github.com/Cubays/cubays/releases/tag/v1.0.0",
  "tag_name": "v1.0.0",
  "name": "Cubays 1.0.0",
  "draft": false,
  "prerelease": false,
  "body": "## 1.0.0\r\n\r\n- Update check",
  "assets": [
    { "name": "Cubays-Setup-1.0.0.exe", "size": 2736455,
      "browser_download_url": "https://github.com/Cubays/cubays/releases/download/v1.0.0/Cubays-Setup-1.0.0.exe" },
    { "name": "Cubays-Setup-1.0.0.exe.sha256", "size": 89,
      "browser_download_url": "https://github.com/Cubays/cubays/releases/download/v1.0.0/Cubays-Setup-1.0.0.exe.sha256" },
    { "name": "insert-rack-1.0.0.zip", "size": 1000,
      "browser_download_url": "https://github.com/Cubays/cubays/releases/download/v1.0.0/insert-rack-1.0.0.zip" },
    { "name": "plain-http.zip", "size": 1, "browser_download_url": "http://example.invalid/plain-http.zip" }
  ]
})";

} // namespace

int main()
{
    // --- repo / minCubays -----------------------------------------------------------------------------------------------
    CHECK(validRepo("Cubays/cubays"));
    CHECK(validRepo("Cubays/cubays-insert-rack"));
    CHECK(validRepo("a-b/x.y_z"));
    CHECK(!validRepo(""));
    CHECK(!validRepo("cubays"));
    CHECK(!validRepo("/cubays"));
    CHECK(!validRepo("Cubays/"));
    CHECK(!validRepo("-Cubays/x"));
    CHECK(!validRepo("Cubays-/x"));
    CHECK(!validRepo("Cu_bays/x"));
    CHECK(!validRepo("Cubays/a/b"));
    CHECK(!validRepo("Cubays/.."));
    CHECK(!validRepo("Cubays/a b"));
    CHECK(!validRepo("https://github.com/Cubays/cubays"));
    CHECK(!validRepo(std::string(40, 'a') + "/x"));
    CHECK(validRepo(std::string(39, 'a') + "/" + std::string(100, 'b')));
    CHECK(!validRepo("a/" + std::string(101, 'b')));
    CHECK(manifestRepo(parsed(R"({"id":"x","repo":"Cubays/cubays-terminal"})")) == "Cubays/cubays-terminal");
    CHECK(manifestRepo(parsed(R"({"id":"x","repo":"  Cubays/cubays-terminal \n"})")) == "Cubays/cubays-terminal");
    CHECK(manifestRepo(parsed(R"({"id":"x"})")).empty());
    CHECK(manifestRepo(parsed(R"({"id":"x","repo":"not a repo"})")).empty());
    CHECK(manifestRepo(parsed(R"({"id":"x","repo":42})")).empty());
    CHECK(manifestMinCubays(parsed(R"({"minCubays":"1.0.0"})")) == "1.0.0");
    CHECK(manifestMinCubays(parsed(R"({})")).empty());
    CHECK(coreSatisfies("", "0.18.2"));
    CHECK(coreSatisfies("1.0.0", "1.0.0"));
    CHECK(coreSatisfies("1.0.0", "1.0.1"));
    CHECK(coreSatisfies("0.20", "1.0.0"));
    CHECK(!coreSatisfies("1.0.0", "0.20.0"));
    CHECK(!coreSatisfies("1.0.0", "1.0.0-rc.1"));
    CHECK(!coreSatisfies("one point oh", "1.0.0"));

    // --- pre-release cores (CU_VERSION_SUFFIX): 1.2.x < 1.3.0-pre.1 < -pre.2 < -pre.10 < 1.3.0 ------------------------
    CHECK(coreSatisfies("1.3.0-pre.1", "1.3.0-pre.1") && coreSatisfies("1.3.0-pre.1", "1.3.0-pre.2"));
    CHECK(coreSatisfies("1.3.0-pre.9", "1.3.0-pre.10") && !coreSatisfies("1.3.0-pre.10", "1.3.0-pre.9"));
    CHECK(coreSatisfies("1.3.0-pre.2", "1.3.0") && !coreSatisfies("1.3.0", "1.3.0-pre.2"));   // "1.3.0" waits for the release
    CHECK(coreSatisfies("1.2.0", "1.3.0-pre.1") && !coreSatisfies("1.3.0-pre.1", "1.2.1"));
    CHECK(targetAllows(AutoTarget::FixesOnly, "1.3.0-pre.2", "1.3.0"));
    // This build's own version: the plain numbers plus the suffix, rankable, below the plain numbers only with a suffix.
    const std::string built = CU_CORE_VERSION, numbers = CU_CORE_NUMBERS, suffix = CU_CORE_SUFFIX;
    CHECK(built == numbers + suffix && (suffix.empty() || suffix[0] == '-'));
    CHECK(coreSatisfies(built, built) && coreSatisfies(built, numbers) && coreSatisfies("1.2.0", built));
    CHECK(coreSatisfies(numbers, built) == suffix.empty());

    // --- a published pre-release, as GitHub answers beside it: "latest" leaves pre-releases out, the list marks them --------
    {
        auto entry = [](const std::string& v, bool pre) {
            const std::string base = "https://github.com/Cubays/cubays/releases/download/v" + v + "/Cubays-Setup-" + v + ".exe";
            return R"({"tag_name":"v)" + v + R"(","prerelease":)" + (pre ? "true" : "false") + R"(,"assets":[{"name":"Cubays-Setup-)" + v +
                   R"(.exe","size":1,"browser_download_url":")" + base + R"("},{"name":"Cubays-Setup-)" + v +
                   R"(.exe.sha256","size":1,"browser_download_url":")" + base + R"(.sha256"}]})";
        };
        Release stable, final;
        std::vector<Release> list;
        CHECK(latestReleaseUrl("Cubays/cubays").ends_with("/releases/latest"));
        CHECK(parseRelease(parsed(entry("1.2.1", false)), stable, "Cubays/cubays") && parseRelease(parsed(entry("1.3.0", false)), final, "Cubays/cubays"));
        CHECK(parseReleaseList(parsed("[" + entry("1.3.0-pre.11", true) + "," + entry("1.2.1", false) + "," + entry("1.2.0", false) + "]"), list, "Cubays/cubays"));
        // 1.2.1 and 1.3.0-pre.11 both hear "up to date", and the list of versions offers the pre-release to nobody.
        CHECK(relationTo(stable.version, "1.2.1") == Relation::Same && relationTo(stable.version, "1.3.0-pre.11") == Relation::Older);
        for (const char* core : { "1.2.1", "1.3.0-pre.11" }) {
            const auto c = buildVersionChoices(list, true, "", {}, core, 15);
            CHECK(c.size() == 2 && c[0].version == "1.2.1" && c[1].version == "1.2.0" && c[0].why == Why::Ok);
        }
        // 1.3.0 is offered to both.
        CHECK(relationTo(final.version, "1.3.0-pre.11") == Relation::Newer && relationTo(final.version, "1.2.1") == Relation::Newer);
        CHECK(pickCoreInstaller(final) && pickChecksum(final, *pickCoreInstaller(final)));
        const std::string log = "## 1.3.0 - d\n- new\n\n## 1.2.1 - d\n- old\n";
        CHECK(sliceChangelog(log, "1.3.0-pre.11", "1.3.0").find("new") != std::string::npos && sliceChangelog(log, "1.3.0-pre.11", "1.3.0").find("old") == std::string::npos);
    }

    // --- release ------------------------------------------------------------------------------------------------------
    CHECK(versionFromTag("v1.2.3") == "1.2.3");
    CHECK(versionFromTag("V0.16.3") == "0.16.3");
    CHECK(versionFromTag("1.2.3") == "1.2.3");
    CHECK(versionFromTag("version-1") == "version-1");
    CHECK(versionFromTag("v") == "v");
    Release r;
    CHECK(parseRelease(parsed(kRelease), r));
    CHECK(r.tag == "v1.0.0");
    CHECK(r.version == "1.0.0");
    CHECK(r.name == "Cubays 1.0.0");
    CHECK(r.htmlUrl == "https://github.com/Cubays/cubays/releases/tag/v1.0.0");
    CHECK(!r.prerelease);
    CHECK(r.assets.size() == 3);   // the http:// asset is dropped
    CHECK(r.assets[0].size == 2736455);
    CHECK(!parseRelease(parsed(R"({"name":"no tag"})"), r));
    CHECK(!parseRelease(parsed(R"([1,2])"), r));
    CHECK(parseRelease(parsed(kRelease), r));
    const Asset* core = pickCoreInstaller(r);
    CHECK(core && core->name == "Cubays-Setup-1.0.0.exe");
    const Asset* sum = core ? pickChecksum(r, *core) : nullptr;
    CHECK(sum && sum->name == "Cubays-Setup-1.0.0.exe.sha256");
    const Asset* zip = pickModZip(r, "insert-rack");
    CHECK(zip && zip->name == "insert-rack-1.0.0.zip");
    CHECK(zip && !pickChecksum(r, *zip));
    CHECK(!pickModZip(r, "insert"));   // "insert-rack-1.0.0.zip" belongs to another mod
    {
        Release two = r;   // two candidates: nothing is guessed
        two.version = "9.9.9";
        two.assets.push_back({ "insert-rack-0.9.0.zip", "https://x.invalid/a", 1 });
        CHECK(!pickModZip(two, "insert-rack"));
        Release odd = r;
        odd.version = "9.9.9";
        odd.assets = { { "INSERT-RACK-v2-win64.ZIP", "https://x.invalid/b", 1 } };
        const Asset* only = pickModZip(odd, "insert-rack");
        CHECK(only && only->name == "INSERT-RACK-v2-win64.ZIP");
        odd.assets = { { "insert-rack-src.zip", "https://x.invalid/s", 1 } };
        CHECK(!pickModZip(odd, "insert-rack"));
        odd.assets = { { "Cubays-Setup-1.exe", "https://x.invalid/c", 1 }, { "Cubays-Setup-2.exe", "https://x.invalid/d", 1 } };
        CHECK(!pickCoreInstaller(odd));
        odd.assets = { { "Cubays-Setup-0.9.exe", "https://x.invalid/e", 1 }, { "Cubays-Setup-debug.exe", "https://x.invalid/f", 1 } };
        const Asset* setup = pickCoreInstaller(odd);
        CHECK(setup && setup->name == "Cubays-Setup-0.9.exe");
    }
    CHECK(latestReleaseUrl("Cubays/cubays") == "https://api.github.com/repos/Cubays/cubays/releases/latest");
    CHECK(changelogUrl("Cubays/cubays-terminal", "v1.0.0", false) ==
          "https://raw.githubusercontent.com/Cubays/cubays-terminal/v1.0.0/CHANGELOG.md");
    CHECK(changelogUrl("Cubays/cubays", "v1.0.0 beta", true) ==
          "https://raw.githubusercontent.com/Cubays/cubays/v1.0.0%20beta/CHANGELOG.zh-CN.md");

    // --- rate limit -----------------------------------------------------------------------------------------------------
    CHECK(rateLimitUntil(403, "0", "1765700000", "", 1765690000) == 1765700000);
    CHECK(rateLimitUntil(429, "0", "1765700000", "", 1765690000) == 1765700000);
    CHECK(rateLimitUntil(403, "", "", "120", 1000) == 1120);
    CHECK(rateLimitUntil(403, "0", "", "", 1000) == 1000 + 3600);
    CHECK(rateLimitUntil(403, "12", "1765700000", "", 1000) == 0);   // forbidden for another reason
    CHECK(rateLimitUntil(200, "0", "1765700000", "", 1000) == 0);
    CHECK(rateLimitUntil(404, "0", "1765700000", "60", 1000) == 0);

    // --- changelog slicing ------------------------------------------------------------------------------------------------
    {
        std::string s = sliceChangelog(kEn, "0.18.2", "1.0.0");
        CHECK(s.rfind("## 1.0.0 - 2026-12-15\n", 0) == 0);
        CHECK(s.find("- Update check") != std::string::npos);
        CHECK(s.find("## 0.0.1 inside a code block") != std::string::npos);   // kept as text of 1.0.0
        CHECK(s.find("## [0.20.0] - 2026-12-14") != std::string::npos);
        CHECK(s.find("## v0.19.0 - 2026-12-14") != std::string::npos);
        CHECK(s.find("0.18.2") == std::string::npos);
        CHECK(s.find("Unreleased") == std::string::npos);
        CHECK(s.find("1.1.0") == std::string::npos);
        CHECK(s.find("# Changelog") == std::string::npos);
        CHECK(s.find("English |") == std::string::npos);
        CHECK(s.size() > 12 && s.substr(s.size() - 12) == "- Text input");   // no trailing blank lines
        CHECK(s.find("- Text input\n") == std::string::npos);
        CHECK(s.find("- Settings page\n\n## v0.19.0") != std::string::npos);   // one blank line between sections
    }
    CHECK(sliceChangelog(kEn, "0.20.0", "1.0.0").find("0.20.0") == std::string::npos);
    CHECK(sliceChangelog(kEn, "0.20.0", "1.0.0").find("## 1.0.0") == 0);
    CHECK(sliceChangelog(kEn, "1.0.0", "1.0.0").empty());
    CHECK(sliceChangelog(kEn, "0.18.2", "0.19.0") == "## v0.19.0 - 2026-12-14\n\n### Added\n- Text input");
    CHECK(sliceChangelog(kEn, "", "0.19.0").find("## 0.18.2") != std::string::npos);   // installed unknown: all up to latest
    CHECK(sliceChangelog(kEn, "1.0.0-rc.1", "1.0.0").rfind("## 1.0.0", 0) == 0);
    CHECK(sliceChangelog("no headings at all\n", "0.1.0", "1.0.0").empty());
    CHECK(sliceChangelog("", "0.1.0", "1.0.0").empty());
    {
        std::string z = sliceChangelog(kZh, "0.18.2", "1.0.0");
        CHECK(z.rfind("## 1.0.0 - 2026-12-15\n", 0) == 0);
        CHECK(z.find('\r') == std::string::npos);
        CHECK(z.find("\xE6\x9B\xB4\xE6\x96\xB0\xE6\xA3\x80\xE6\x9F\xA5") != std::string::npos);
        CHECK(z.find("## 0.20.0") != std::string::npos);
        CHECK(z.find("0.18.2") == std::string::npos);
        CHECK(z.find("\xEF\xBB\xBF") == std::string::npos);
        CHECK(chooseNotes(z, "en", "body", true) == z);
        CHECK(chooseNotes(z, "en", "body", false) == "en");
        CHECK(chooseNotes("", "en", "body", true) == "en");
        CHECK(chooseNotes("", "", " ## 1.0.0\r\n- x \n", true) == "## 1.0.0\n- x");
    }
    {
        std::string big = "## 2.0.0\n" + std::string(kNotesMax, 'a') + "\n## 1.0.0\n- b\n";
        std::string s = sliceChangelog(big, "0.1.0", "2.0.0");
        CHECK(s.rfind("## 2.0.0", 0) == 0);                // the first section is kept even when large
        CHECK(s.find("## 1.0.0") == std::string::npos);    // the next would pass the cap
        std::string body = std::string(kNotesMax - 1, 'a') + "\xE6\x9B\xB4";   // a 3-byte character across the cap
        std::string cut = chooseNotes("", "", body, false);
        CHECK(cut.size() == kNotesMax - 1);
        body = std::string(kNotesMax - 3, 'a') + "\xE6\x9B\xB4" + "b";            // a whole character right at the cap
        CHECK(chooseNotes("", "", body, false) == body.substr(0, kNotesMax));
        body = std::string(kNotesMax - 2, 'a') + "\xF0\x9F\x8E\xB5";            // a 4-byte character across the cap
        CHECK(chooseNotes("", "", body, false) == std::string(kNotesMax - 2, 'a'));
    }

    // --- sha256 -----------------------------------------------------------------------------------------------------------
    const std::string hexAbc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    CHECK(sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256Hex("abc") == hexAbc);
    CHECK(sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    {
        wchar_t tmp[MAX_PATH], file[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        GetTempFileNameW(tmp, L"cuu", 0, file);
        std::string big(300 * 1024, 'x');   // more than one read buffer
        FILE* f = _wfopen(file, L"wb");
        if (f) { fwrite(big.data(), 1, big.size(), f); fclose(f); }
        std::string h;
        CHECK(sha256File(file, h));
        CHECK(h == sha256Hex(big));
        DeleteFileW(file);
        CHECK(!sha256File(file, h));
        CHECK(h.empty());
    }
    {
        std::string upper = "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD";
        std::string h;
        CHECK(parseSha256File(hexAbc, "x.zip", h) && h == hexAbc);
        CHECK(parseSha256File(upper + "\r\n", "x.zip", h) && h == hexAbc);              // Get-FileHash style, CRLF
        CHECK(parseSha256File("\xEF\xBB\xBF" + upper + "\r\n", "x.zip", h) && h == hexAbc);   // BOM (PowerShell 5 Out-File)
        CHECK(parseSha256File(hexAbc + "  x.zip\n", "x.zip", h) && h == hexAbc);       // sha256sum
        CHECK(parseSha256File(hexAbc + " *x.zip\n", "x.zip", h) && h == hexAbc);       // sha256sum -b
        CHECK(parseSha256File(hexAbc + "  X.ZIP\n", "x.zip", h) && h == hexAbc);
        CHECK(!parseSha256File(hexAbc + "  other.zip\n", "x.zip", h) && h.empty());
        std::string other(64, '0');
        CHECK(parseSha256File(other + "  a.zip\n" + hexAbc + "  x.zip\n\n", "x.zip", h) && h == hexAbc);
        CHECK(!parseSha256File(other + "  a.zip\n" + hexAbc + "  b.zip\n", "x.zip", h));
        CHECK(!parseSha256File("", "x.zip", h));
        CHECK(!parseSha256File("\n\n", "x.zip", h));
        CHECK(!parseSha256File(hexAbc.substr(1), "x.zip", h));                         // 63 digits
        CHECK(!parseSha256File(hexAbc + "0", "x.zip", h));                             // 65 digits
        CHECK(!parseSha256File("g" + hexAbc.substr(1), "x.zip", h));
        CHECK(parseSha256File(hexAbc + "  ", "x.zip", h) && h == hexAbc);            // trailing blanks: a bare digest
        CHECK(!parseSha256File(hexAbc + " *", "x.zip", h));
        CHECK(!parseSha256File(std::string(kChecksumFileMax + 1, ' '), "x.zip", h));
    }

    // --- state file ---------------------------------------------------------------------------------------------------------
    {
        State s;
        s.lastCheck = 1765690000;
        s.rateLimitedUntil = 1765693600;
        RepoCache c;
        c.etag = "W/\"0123abcd\"";
        CHECK(parseRelease(parsed(kRelease), c.release));
        c.release.body = "line \"one\"\n\\ two \xE6\x9B\xB4\t";
        s.repos[repoKey("Cubays/Cubays")] = c;
        s.repos["cubays/cubays-terminal"] = RepoCache{ "", Release{ "v1.0.0", "1.0.0" } };
        std::string text = writeState(s);
        State back;
        CHECK(parseState(text, back));
        CHECK(back.lastCheck == s.lastCheck);
        CHECK(back.rateLimitedUntil == s.rateLimitedUntil);
        CHECK(back.repos.size() == 2);
        const RepoCache& b = back.repos["cubays/cubays"];
        CHECK(b.etag == c.etag);
        CHECK(b.release.tag == "v1.0.0" && b.release.version == "1.0.0");
        CHECK(b.release.body == c.release.body);
        CHECK(b.release.htmlUrl == c.release.htmlUrl);
        CHECK(b.release.assets.size() == 3 && b.release.assets[1].name == "Cubays-Setup-1.0.0.exe.sha256");
        CHECK(b.release.assets[0].size == 2736455);
        CHECK(back.repos["cubays/cubays-terminal"].release.assets.empty());
        CHECK(writeState(back) == text);   // stable
        State empty;
        CHECK(parseState(writeState(empty), back) && back.repos.empty() && back.lastCheck == 0);
        CHECK(!parseState("", back));
        CHECK(!parseState("{\"format\":2}", back));
        CHECK(!parseState("{\"format\":1,", back));
        CHECK(parseState(R"({"format":1,"lastCheck":-5,"repos":{"bad repo":{"release":{"tag_name":"v1"}},"a/b":{"release":{}}}})", back));
        CHECK(back.lastCheck == 0 && back.repos.empty());
        CHECK(repoKey("Cubays/Cubays-Terminal") == "cubays/cubays-terminal");
    }

    // --- how often: every start, daily, weekly -----------------------------------------------------------------------------
    {
        const int64_t t = 1765690000;
        CHECK(automaticDue(Frequency::Daily, 0, t));                          // never checked
        CHECK(!automaticDue(Frequency::Daily, t, t));
        CHECK(!automaticDue(Frequency::Daily, t - kCheckInterval + 1, t));   // 23:59:59 ago
        CHECK(automaticDue(Frequency::Daily, t - kCheckInterval, t));        // a day ago
        CHECK(automaticDue(Frequency::Daily, t - 3 * kCheckInterval, t));
        CHECK(!automaticDue(Frequency::Daily, t + 60 * 60, t));               // an hour ahead: clock drift, not due
        CHECK(automaticDue(Frequency::Daily, t + 60 * 60 + 1, t));            // further ahead: the clock was set back
        CHECK(automaticDue(Frequency::EveryStart, t, t));                     // every start: always, whatever the last check says
        CHECK(automaticDue(Frequency::EveryStart, t - 1, t) && automaticDue(Frequency::EveryStart, 0, t));
        CHECK(!automaticDue(Frequency::Weekly, t - kCheckInterval, t));       // a week: a day ago is not enough
        CHECK(!automaticDue(Frequency::Weekly, t - 6 * kCheckInterval, t));
        CHECK(!automaticDue(Frequency::Weekly, t - kWeekInterval + 1, t));
        CHECK(automaticDue(Frequency::Weekly, t - kWeekInterval, t));
        CHECK(automaticDue(Frequency::Weekly, 0, t) && automaticDue(Frequency::Weekly, t + 60 * 60 + 1, t));
        CHECK(!automaticDue(Frequency::Weekly, t + 60 * 60, t));
    }

    // --- the settings and their stored names ----------------------------------------------------------------------------
    {
        CHECK(modeFromName("off") == Mode::Off && modeFromName("notify") == Mode::Notify && modeFromName("install") == Mode::Install);
        CHECK(modeFromName("") == kDefaultMode && modeFromName("Install") == kDefaultMode && kDefaultMode == Mode::Notify);   // exact names only
        CHECK(targetFromName("latest") == AutoTarget::Latest && targetFromName("fixes") == AutoTarget::FixesOnly && targetFromName("x") == AutoTarget::Latest);
        CHECK(frequencyFromName("start") == Frequency::EveryStart && frequencyFromName("daily") == Frequency::Daily &&
              frequencyFromName("weekly") == Frequency::Weekly && frequencyFromName("hourly") == Frequency::Daily);
        for (Mode m : { Mode::Off, Mode::Notify, Mode::Install }) CHECK(modeFromName(modeName(m)) == m);
        for (AutoTarget t : { AutoTarget::Latest, AutoTarget::FixesOnly }) CHECK(targetFromName(targetName(t)) == t);
        for (Frequency f : { Frequency::EveryStart, Frequency::Daily, Frequency::Weekly }) CHECK(frequencyFromName(frequencyName(f)) == f);
    }

    // --- Fixes only: a patch release inside the installed major.minor -------------------------------------------------------
    {
        CHECK(targetAllows(AutoTarget::FixesOnly, "1.2.0", "1.2.1"));
        CHECK(targetAllows(AutoTarget::FixesOnly, "1.2.3", "1.2.10"));
        CHECK(targetAllows(AutoTarget::FixesOnly, "1.2.0", "v1.2.1"));          // a tag's leading v
        CHECK(targetAllows(AutoTarget::FixesOnly, "v1.2.0", "1.2.1"));
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.0", "1.3.0"));          // a new minor is notified, not installed
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.5", "1.3.0"));
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.0", "2.0.0"));          // nor a new major
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.0", "1.10.0"));         // 10 is not 1
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.0", "1.2.0"));          // not newer
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.1", "1.2.0"));          // older
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.0", "1.1.9"));
        CHECK(targetAllows(AutoTarget::FixesOnly, "1.2.0-rc.1", "1.2.0"));      // the release after its candidate
        CHECK(targetAllows(AutoTarget::FixesOnly, "1.2.0+7", "1.2.1+8"));       // build metadata is no part of it
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.0", "1.3.0-rc.1"));
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1", "1.0.1"));              // no minor: not a fix by this rule
        CHECK(!targetAllows(AutoTarget::FixesOnly, "1.2.0", "banana"));         // not a version
        CHECK(!targetAllows(AutoTarget::FixesOnly, "", "1.2.1"));
        CHECK(targetAllows(AutoTarget::Latest, "1.2.0", "1.3.0") && targetAllows(AutoTarget::Latest, "1.2.0", "2.0.0") &&
              targetAllows(AutoTarget::Latest, "1.2.0", "1.2.1"));
        CHECK(!targetAllows(AutoTarget::Latest, "1.2.0", "1.2.0") && !targetAllows(AutoTarget::Latest, "1.2.0", "1.1.0"));
        CHECK(!targetAllows(AutoTarget::Latest, "1.2.0", "banana"));
    }

    // --- download mirrors -----------------------------------------------------------------------------------------------------
    {
        CHECK(parseMirrors("").empty() && parseMirrors("   \n \t").empty());
        CHECK(parseMirrors("https://m.example/").size() == 1 && parseMirrors("https://m.example/")[0] == "https://m.example/");
        CHECK(parseMirrors("https://m.example")[0] == "https://m.example/");                    // a '/' is added
        CHECK(parseMirrors("https://m.example/?u=")[0] == "https://m.example/?u=");            // a query prefix is left as it is
        CHECK(parseMirrors("https://m.example/x?")[0] == "https://m.example/x?" && parseMirrors("https://m.example/x&")[0] == "https://m.example/x&");
        CHECK(parseMirrors("HTTPS://M.example/")[0] == "https://M.example/");                  // the scheme is lower case
        {
            auto m = parseMirrors("https://a.example/\r\nhttps://b.example/p/ https://c.example\n\n  https://d.example/");   // lines or spaces
            CHECK(m.size() == 4 && m[0] == "https://a.example/" && m[1] == "https://b.example/p/" && m[2] == "https://c.example/" &&
                  m[3] == "https://d.example/");
        }
        CHECK(parseMirrors("http://m.example/").empty());                                       // https only
        CHECK(parseMirrors("ftp://m.example/ m.example https:// https:/// https://-x").size() == 0);
        CHECK(parseMirrors("https://m.example/a\"b https://m.example/<x> https://m.example/a'b https://m.example/a\\b").empty());
        CHECK(parseMirrors("https://m.example/\x01").empty() && parseMirrors("https://m.example/\xC3\xA9").empty());   // control, non-ASCII
        CHECK(parseMirrors("https://A.example/ https://a.example/").size() == 1);              // the same twice
        CHECK(parseMirrors("nonsense https://ok.example/ http://no.example/")[0] == "https://ok.example/" &&
              parseMirrors("nonsense https://ok.example/ http://no.example/").size() == 1);   // bad entries are skipped, good ones stay
        CHECK(parseMirrors("https://" + std::string(kMirrorLenMax, 'a')).empty());              // too long
        {
            std::string many;
            for (int i = 0; i < 20; ++i) many += "https://m" + std::to_string(i) + ".example/\n";
            auto m = parseMirrors(many);
            CHECK(m.size() == kMirrorsMax && m[0] == "https://m0.example/" && m.back() == "https://m7.example/");
        }
        // the address of a download: prefix + the GitHub address, nothing else changed
        const std::string gh = "https://github.com/Cubays/cubays-terminal/releases/download/v1.0.0/terminal-1.0.0.zip";
        CHECK(mirrorUrl("https://m.example/", gh) == "https://m.example/" + gh);
        CHECK(mirrorUrl("https://m.example/?u=", gh) == "https://m.example/?u=" + gh);
        // the order: a download tries the mirrors first, GitHub last; metadata GitHub first, the mirrors after
        const std::vector<std::string> mir = { "https://a.example/", "https://b.example/" };
        auto dl = candidateUrls(gh, mir, UrlUse::Download);
        CHECK(dl.size() == 3 && dl[0] == "https://a.example/" + gh && dl[1] == "https://b.example/" + gh && dl[2] == gh);
        auto md = candidateUrls(gh, mir, UrlUse::Metadata);
        CHECK(md.size() == 3 && md[0] == gh && md[1] == "https://a.example/" + gh && md[2] == "https://b.example/" + gh);
        CHECK(candidateUrls(gh, {}, UrlUse::Download) == std::vector<std::string>{ gh });          // no mirrors: GitHub alone, both ways
        CHECK(candidateUrls(gh, {}, UrlUse::Metadata) == std::vector<std::string>{ gh });
        // what sends a request on to the next address
        CHECK(!tryNextCandidate(UrlUse::Download, 200));
        for (int st : { 0, 301, 304, 403, 404, 429, 500, 502 }) CHECK(tryNextCandidate(UrlUse::Download, st));   // a download takes only a 200
        for (int st : { 200, 304, 301, 403, 404, 429 }) CHECK(!tryNextCandidate(UrlUse::Metadata, st));         // GitHub's own answers stay
        for (int st : { 0, 500, 502, 503, 599 }) CHECK(tryNextCandidate(UrlUse::Metadata, st));                // nothing, or a broken server
    }

    // --- the release list and the version choice ----------------------------------------------------------------------------
    {
        CHECK(releaseListUrl("Cubays/cubays-terminal") == "https://api.github.com/repos/Cubays/cubays-terminal/releases?per_page=30");
        CHECK(rawFileUrl("Cubays/cubays-terminal", "v1.2.0", "mod.json") == "https://raw.githubusercontent.com/Cubays/cubays-terminal/v1.2.0/mod.json");
        CHECK(rawFileUrl("a/b", "rel/1 x", "mod.json") == "https://raw.githubusercontent.com/a/b/rel/1%20x/mod.json");
        const std::string list = R"([
          {"tag_name":"v1.0.0","assets":[{"name":"terminal-1.0.0.zip","browser_download_url":"https://github.com/x/x/releases/download/t/terminal-1.0.0.zip","size":10},
                                         {"name":"terminal-1.0.0.zip.sha256","browser_download_url":"https://github.com/x/x/releases/download/t/terminal-1.0.0.zip.sha256","size":90}]},
          {"tag_name":"v1.2.0","assets":[{"name":"terminal-1.2.0.zip","browser_download_url":"https://github.com/x/x/releases/download/t/terminal-1.2.0.zip","size":10},
                                         {"name":"terminal-1.2.0.zip.sha256","browser_download_url":"https://github.com/x/x/releases/download/t/terminal-1.2.0.zip.sha256","size":90}]},
          {"tag_name":"v1.1.0","assets":[{"name":"terminal-1.1.0.zip","browser_download_url":"https://github.com/x/x/releases/download/t/terminal-1.1.0.zip","size":10},
                                         {"name":"terminal-1.1.0.zip.sha256","browser_download_url":"https://github.com/x/x/releases/download/t/terminal-1.1.0.zip.sha256","size":90}]},
          {"tag_name":"v1.3.0-rc.1","prerelease":true,"assets":[]},
          {"tag_name":"v0.9.0","assets":[{"name":"terminal-0.9.0.zip","browser_download_url":"https://github.com/x/x/releases/download/t/terminal-0.9.0.zip","size":10}]},
          {"tag_name":"nightly","assets":[]},
          {"tag_name":"1.0.0","assets":[{"name":"terminal-1.0.0.zip","browser_download_url":"https://github.com/y/y/releases/download/t/terminal-1.0.0.zip","size":10},
                                        {"name":"terminal-1.0.0.zip.sha256","browser_download_url":"https://github.com/y/y/releases/download/t/terminal-1.0.0.zip.sha256","size":90}]},
          {"name":"no tag"}
        ])";
        std::vector<Release> rel;
        CHECK(parseReleaseList(parsed(list), rel) && rel.size() == 7);          // the entry without a tag is skipped
        CHECK(!parseReleaseList(parsed(R"({"a":1})"), rel) && rel.empty());
        CHECK(parseReleaseList(parsed("[]"), rel) && rel.empty());
        CHECK(parseReleaseList(parsed(list), rel));
        const std::map<std::string, std::string> none;
        // newest first, one per version (the second "1.0.0" is dropped), no prerelease, no tag that is no version
        auto c = buildVersionChoices(rel, false, "terminal", none, "1.0.0", 15);
        CHECK(c.size() == 4 && c[0].version == "1.2.0" && c[1].version == "1.1.0" && c[2].version == "1.0.0" && c[3].version == "0.9.0");
        CHECK(c[0].package.name == "terminal-1.2.0.zip" && c[0].checksum.name == "terminal-1.2.0.zip.sha256" && c[0].why == Why::Ok);
        CHECK(c[2].package.url == "https://github.com/x/x/releases/download/t/terminal-1.0.0.zip");              // the first of the two 1.0.0
        CHECK(c[3].why == Why::NoPackage && c[3].package.name == "terminal-0.9.0.zip" && c[3].checksum.name.empty());   // no .sha256: not offered
        CHECK(buildVersionChoices(rel, false, "terminal", none, "1.0.0", 2).size() == 2);                              // the cap
        CHECK(buildVersionChoices(rel, false, "terminal", none, "1.0.0", 0).empty());
        // a version whose mod.json wants a newer core is disabled; unknown minCubays is not a reason
        const std::map<std::string, std::string> mins = { { "v1.2.0", "1.1.0" }, { "v1.1.0", "1.0.0" }, { "v1.0.0", "" } };
        auto d = buildVersionChoices(rel, false, "terminal", mins, "1.0.0", 15);
        CHECK(d.size() == 4 && d[0].why == Why::NeedsNewerCore && d[0].minCubays == "1.1.0");     // core 1.0.0 < 1.1.0
        CHECK(d[1].why == Why::Ok && d[1].minCubays == "1.0.0");                                  // exactly the core
        CHECK(d[2].why == Why::Ok && d[2].minCubays.empty());
        auto e = buildVersionChoices(rel, false, "terminal", mins, "1.1.0", 15);
        CHECK(e[0].why == Why::Ok);                                                                // a newer core enables it
        auto f = buildVersionChoices(rel, false, "terminal", { { "v1.2.0", "banana" } }, "9.9.9", 15);
        CHECK(f[0].why == Why::NeedsNewerCore);                                                    // a minCubays that cannot be ranked: not satisfied
        // another mod's assets are not this mod's
        CHECK(buildVersionChoices(rel, false, "term", none, "1.0.0", 15).size() == 4 && buildVersionChoices(rel, false, "term", none, "1.0.0", 15)[0].why == Why::NoPackage);
        // the core's list: the setup, whatever "minCubays" says
        std::vector<Release> coreRel;
        CHECK(parseReleaseList(parsed(R"([{"tag_name":"v1.1.0","assets":[{"name":"Cubays-Setup-1.1.0.exe","browser_download_url":"https://github.com/x/x/releases/download/t/Cubays-Setup-1.1.0.exe"},
              {"name":"Cubays-Setup-1.1.0.exe.sha256","browser_download_url":"https://github.com/x/x/releases/download/t/Cubays-Setup-1.1.0.exe.sha256"}]},
              {"tag_name":"v1.0.0","assets":[]}])"), coreRel));
        auto g = buildVersionChoices(coreRel, true, "", { { "v1.1.0", "99.0.0" } }, "1.0.0", 15);
        CHECK(g.size() == 2 && g[0].why == Why::Ok && g[0].package.name == "Cubays-Setup-1.1.0.exe" && g[1].why == Why::NoPackage);
    }

    // --- downgrade detection ---------------------------------------------------------------------------------------------------
    {
        CHECK(relationTo("1.1.0", "1.2.0") == Relation::Older);
        CHECK(relationTo("0.9.9", "1.0.0") == Relation::Older);
        CHECK(relationTo("1.0.0-rc.1", "1.0.0") == Relation::Older);        // a candidate is below its release
        CHECK(relationTo("1.2.0", "1.2.0") == Relation::Same && relationTo("v1.2.0", "1.2.0") == Relation::Same);
        CHECK(relationTo("1.2.1", "1.2.0") == Relation::Newer && relationTo("1.10.0", "1.9.0") == Relation::Newer);
        CHECK(relationTo("banana", "1.2.0") == Relation::Unknown && relationTo("1.2.0", "") == Relation::Unknown);
        const Question q = downgradeQuestion("Terminal", "1.2.0", "1.0.0", false);
        CHECK(q.text.find("1.0.0") != std::string::npos && q.text.find("1.2.0") != std::string::npos && q.text.find("\"Terminal\"") != std::string::npos);
        CHECK(q.text.find("older") != std::string::npos && q.text.find("may not be understood") != std::string::npos);
        CHECK(q.cancel == "Cancel" && q.confirm == "Install Older Version");
        const Question z = downgradeQuestion("Terminal", "1.2.0", "1.0.0", true);
        CHECK(z.text.find("\xE2\x80\x9C" "Terminal" "\xE2\x80\x9D") != std::string::npos && z.text.find("1.0.0") != std::string::npos);
        CHECK(z.text.find("\xE6\x97\xA7") != std::string::npos);                          // 旧
        CHECK(z.cancel == "\xE5\x8F\x96\xE6\xB6\x88" && z.confirm == "\xE5\xAE\x89\xE8\xA3\x85\xE6\x97\xA7\xE7\x89\x88\xE6\x9C\xAC");
    }

    // --- the notices of the automatic install -------------------------------------------------------------------------------------
    {
        AutoInstallSummary a;
        a.staged = { "Terminal 1.0.1" };
        NoticeText n = autoInstallNotice(a, false);
        CHECK(n.title == "Cubays updates" && !n.failure && n.lines.size() == 2);
        CHECK(n.lines[0] == "1 mod update downloaded. It installs when Cubase starts next:" && n.lines[1] == "Terminal 1.0.1");
        a.staged = { "A 1", "B 2", "C 3", "D 4", "E 5" };
        a.others = { "Cubays 1.1.0" };
        a.failed = 2;
        n = autoInstallNotice(a, false);
        CHECK(n.lines[0] == "5 mod updates downloaded. They install when Cubase starts next:");
        CHECK(n.lines[1] == "A 1" && n.lines[3] == "C 3" && n.lines[4] == "and 2 more");           // kNoticeNames = 4: three names and the rest
        CHECK(n.lines[5] == "Not installed automatically:" && n.lines[6] == "Cubays 1.1.0");
        CHECK(n.lines.back() == "2 updates could not be downloaded." && !n.failure);
        AutoInstallSummary lost;
        lost.failed = 1;
        n = autoInstallNotice(lost, false);
        CHECK(n.failure && n.lines.size() == 1 && n.lines[0] == "1 update could not be downloaded.");
        CHECK(autoInstallNotice(a, true).lines[0] == "\xE5\xB7\xB2\xE4\xB8\x8B\xE8\xBD\xBD 5 \xE4\xB8\xAA Mod \xE6\x9B\xB4\xE6\x96\xB0\xEF\xBC\x8C\xE4\xB8\x8B\xE6\xAC\xA1\xE5\x90\xAF\xE5\x8A\xA8 Cubase \xE6\x97\xB6\xE5\xAE\x89\xE8\xA3\x85\xEF\xBC\x9A");
        n = autoInstalledNotice({ "Terminal 1.0.1", "Cuantify 2.0.0" }, false);
        CHECK(n.lines.size() == 3 && n.lines[0] == "Updated automatically when Cubase started:" && n.lines[2] == "Cuantify 2.0.0" && !n.failure);
    }

    // --- the notice after a check ----------------------------------------------------------------------------------------
    {
        CheckSummary s;
        s.reached = true;
        NoticeText n = checkNotice(s, false);
        CHECK(!n.failure && n.title == "Cubays updates" && n.lines.size() == 1 && n.lines[0] == "Everything is up to date.");
        n = checkNotice(s, true);
        CHECK(n.title == "Cubays \xE6\x9B\xB4\xE6\x96\xB0" && n.lines[0] == "\xE6\x89\x80\xE6\x9C\x89\xE5\x86\x85\xE5\xAE\xB9\xE9\x83\xBD\xE6\x98\xAF\xE6\x9C\x80\xE6\x96\xB0\xE7\x9A\x84\xE3\x80\x82");
        s.available = { "Cuantify 1.1.0" };
        n = checkNotice(s, false);
        CHECK(!n.failure && n.lines.size() == 2 && n.lines[0] == "1 update available:" && n.lines[1] == "Cuantify 1.1.0");
        s.available = { "Cubays 1.0.1", "Cuantify 1.1.0", "Terminal 1.0.1" };
        n = checkNotice(s, false);
        CHECK(n.lines.size() == 4 && n.lines[0] == "3 updates available:" && n.lines[3] == "Terminal 1.0.1");
        n = checkNotice(s, true);
        CHECK(n.lines.size() == 4 && n.lines[0] == "\xE6\x9C\x89 3 \xE4\xB8\xAA\xE5\x8F\xAF\xE7\x94\xA8\xE6\x9B\xB4\xE6\x96\xB0\xEF\xBC\x9A");
        s.available = { "a 1", "b 1", "c 1", "d 1", "e 1", "f 1" };         // names are capped
        n = checkNotice(s, false);
        CHECK(n.lines.size() == 1 + kNoticeNames && n.lines[0] == "6 updates available:" && n.lines[kNoticeNames - 1] == "c 1" &&
              n.lines.back() == "and 3 more");
        s.available = { "a 1", "b 1", "c 1", "d 1" };                         // exactly the cap: all named
        n = checkNotice(s, false);
        CHECK(n.lines.size() == 5 && n.lines[4] == "d 1");
        s.available.clear();
        s.failed = 2;
        n = checkNotice(s, false);
        CHECK(!n.failure && n.lines.size() == 2 && n.lines[1] == "2 items could not be checked.");
        s.failed = 1;
        CHECK(checkNotice(s, false).lines.back() == "1 item could not be checked.");
        s.reached = false;
        s.error = "timed out";
        n = checkNotice(s, false);
        CHECK(n.failure && n.lines.size() == 2 && n.lines[0] == "Could not reach GitHub. No update check was made." && n.lines[1] == "timed out");
        s.error.clear();
        CHECK(checkNotice(s, false).lines.size() == 1);
        s.retryAtText = "14:05";
        n = checkNotice(s, false);
        CHECK(n.failure && n.lines.size() == 1 && n.lines[0] == "GitHub's request limit is reached. Try again after 14:05.");
        CHECK(checkNotice(s, true).lines[0].find("14:05") != std::string::npos);
        // How long it stays up: 30 s under Notify only, the 5 s default otherwise (Install with nothing staged)
        CHECK(checkNoticeMs(Mode::Notify) == 30000 && checkNoticeMs(kDefaultMode) == 30000);
        CHECK(checkNoticeMs(Mode::Install) == 5000 && checkNoticeMs(Mode::Off) == 5000);
    }

    // --- the core's setup was started: "started", never "updated" (the user may cancel it at "close Cubase") ---------------
    {
        NoticeText n = setupStartedNotice(false);
        CHECK(n.title == "Cubays updates" && !n.failure && n.lines.size() == 2);
        CHECK(n.lines[0] == "Setup started." && n.lines[1] == "Finish it as it asks, then restart Cubase.");
        for (const std::string& l : n.lines) CHECK(l.find("pdated") == std::string::npos && l.find("nstalled") == std::string::npos);
        NoticeText z = setupStartedNotice(true);
        CHECK(z.title == "Cubays \xE6\x9B\xB4\xE6\x96\xB0" && !z.failure && z.lines.size() == 2);
        CHECK(z.lines[0] == "\xE5\xAE\x89\xE8\xA3\x85\xE7\xA8\x8B\xE5\xBA\x8F\xE5\xB7\xB2\xE5\x90\xAF\xE5\x8A\xA8\xE3\x80\x82" && z.lines[1] == "\xE6\x8C\x89\xE6\x8F\x90\xE7\xA4\xBA\xE5\xAE\x8C\xE6\x88\x90\xE5\xAE\x89\xE8\xA3\x85\xEF\xBC\x8C\xE7\x84\xB6\xE5\x90\x8E\xE9\x87\x8D\xE5\x90\xAF\x20\x43\x75\x62\x61\x73\x65\xE3\x80\x82");
        for (const std::string& l : z.lines) CHECK(l.find("\xE5\xB7\xB2\xE6\x9B\xB4\xE6\x96\xB0") == std::string::npos);   // no "已更新" (updated)
    }

    // --- changelog viewer ---------------------------------------------------------------------------------------------------
    {
        using namespace cucu::changelog;
        CHECK(headingVersion("## 1.2.3 - 2026-12-15") == "1.2.3");
        CHECK(headingVersion("## [1.2.3] - date") == "1.2.3" && headingVersion("## v1.2.3") == "1.2.3");
        CHECK(headingVersion("## Unreleased").empty() && headingVersion("##").empty() && headingVersion("").empty());

        CHECK(plainText("**Breaking:** Rename `a` to `b`") == "Breaking: Rename a to b");
        CHECK(plainText("_Initial release._") == "Initial release." && plainText("*note*") == "note");
        CHECK(plainText("snake_case_name stays, 2*3*4 too") == "snake_case_name stays, 2*3*4 too");
        CHECK(plainText("See [the guide](https://x/y) and [bracket]") == "See the guide and [bracket]");
        CHECK(plainText("\\_x\\_ and __bold__") == "_x_ and bold");
        CHECK(plainText("  spaced  ") == "spaced" && plainText("").empty());

        const std::string local =
            "English | [\xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87](CHANGELOG.zh-CN.md)\n\n# Changelog\n\n"
            "## Unreleased\n\n### Added\n- Not out yet\n\n"
            "## 1.1.0 - 2026-12-20\n\n### Added\n- Above the installed version\n\n"
            "## 1.0.0 - 2026-12-15\r\n\r\n### Added\r\n- **Update check:** shows `new` versions\r\n- Second entry\r\n  continues here\r\n\r\n"
            "### Fixed\n- See [the guide](https://x/y)\n\n"
            "## [0.9.0] - 2026-12-01\n\nFirst line\nsecond line\n\n```\n## 0.0.1 in a code block\n```\n\n"
            "## Notes\n\n- no version, left out\n";
        const std::string installedOnly =
            "V1.0.0 - 2026-12-15\nGAdded\nIUpdate check: shows new versions\nISecond entry continues here\nGFixed\nISee the guide\n"
            "V0.9.0 - 2026-12-01\nTFirst line second line\nT## 0.0.1 in a code block\n";
        CHECK(viewText(local, "1.0.0", "", "") == installedOnly);
        // an installed version that cannot be ranked keeps every version section
        std::string all = viewText(local, "", "", "");
        CHECK(all.find("V1.1.0 - 2026-12-20\n") == 0 && all.find("Above the installed version") != std::string::npos);
        CHECK(all.find("Not out yet") == std::string::npos && all.find("no version") == std::string::npos);
        CHECK(viewText("", "1.0.0", "", "").empty());
        CHECK(viewText("# Changelog\n\nnothing\n", "1.0.0", "", "").empty());

        // an update: the new versions on top, marked, the installed history below; a version the file has is not shown twice
        const std::string remote =
            "## 1.2.0 - 2026-12-25\n\n### Fixed\n- Newest fix\n\n## 1.1.0 - 2026-12-20\n\n### Added\n- Middle feature\n\n"
            "## 1.0.0 - 2026-12-15\n\n### Added\n- Duplicate of the installed one\n";
        std::string upd = viewText(local, "1.0.0", remote, "1.2.0");
        CHECK(upd == "N1.2.0 - 2026-12-25\nGFixed\nINewest fix\nN1.1.0 - 2026-12-20\nGAdded\nIMiddle feature\n" + installedOnly);
        CHECK(upd.find("Duplicate") == std::string::npos);
        // no CHANGELOG installed (a mod from before they were shipped): only what the update brings
        CHECK(viewText("", "1.0.0", remote, "1.2.0").find("V") == std::string::npos);
        CHECK(viewText("", "1.0.0", remote, "1.2.0").rfind("N1.2.0", 0) == 0);
        // a release body that is no changelog: one section for the latest version
        CHECK(viewText(local, "1.0.0", "Fixes things.\n\n## What's new\n- one\n- **two**\n", "1.2.0") ==
              "N1.2.0\nTFixes things.\nGWhat's new\nIone\nItwo\n" + installedOnly);
        // notes that stop short of the latest release: its heading alone leads
        CHECK(viewText(local, "1.0.0", "## 1.1.0 - d\n- x\n", "1.2.0") == "N1.2.0\nN1.1.0 - d\nIx\n" + installedOnly);
        // nothing came with the update: a heading, no lines
        CHECK(viewText(local, "1.0.0", "", "1.1.0") == "N1.1.0\n" + installedOnly);
        // the latest version is already in the installed history: no update to show
        CHECK(viewText(local, "1.0.0", "", "1.0.0") == installedOnly);
        // the zh file goes through the same code
        std::string zhLocal = "[English](CHANGELOG.md) | \xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87\n\n# \xE6\x9B\xB4\xE6\x96\xB0\xE6\x97\xA5\xE5\xBF\x97\n\n"
                              "## 1.0.0 - 2026-12-15\n\n### \xE6\x96\xB0\xE5\xA2\x9E\n- \xE6\x96\xB0\xE5\xA2\x9E**\xE6\x9B\xB4\xE6\x96\xB0\xE6\xA3\x80\xE6\x9F\xA5**\n";
        CHECK(viewText(zhLocal, "1.0.0", "", "") == "V1.0.0 - 2026-12-15\nG\xE6\x96\xB0\xE5\xA2\x9E\nI\xE6\x96\xB0\xE5\xA2\x9E\xE6\x9B\xB4\xE6\x96\xB0\xE6\xA3\x80\xE6\x9F\xA5\n");
        // a prerelease below the installed version still ranks as history
        CHECK(viewText("## 1.0.0-rc.1 - d\n- a\n## 1.0.0 - d\n- b\n", "1.0.0", "", "").find("1.0.0-rc.1") != std::string::npos);
        // an installed pre-release shows the section of the version it leads to, not later ones; once that version is out
        // it is an update like any other
        const std::string pre = "## 1.4.0 - d\n- c\n## 1.3.0 - d\n- b\n## 1.2.0 - d\n- a\n";
        CHECK(viewText(pre, "1.3.0-pre.1", "", "") == "V1.3.0 - d\nIb\nV1.2.0 - d\nIa\n");
        CHECK(viewText(pre, "1.3.0-pre.1", "", "") == viewText(pre, "1.3.0", "", ""));
        CHECK(viewText(pre, "1.3.0-pre.1", "## 1.3.0 - d\n- b2\n", "1.3.0") == "N1.3.0 - d\nIb2\nV1.2.0 - d\nIa\n");
        CHECK(viewText(pre, "1.2.0+b-1", "", "") == "V1.2.0 - d\nIa\n");       // "-" in build metadata is no pre-release
        // the view is capped at whole sections, the newest first
        std::string big;
        for (int i = 3000; i >= 1; --i) big += "## 1.0." + std::to_string(i) + " - d\n\n### Added\n- " + std::string(100, 'x') + "\n\n";
        std::string capped = viewText(big, "1.0.3000", "", "");
        CHECK(capped.size() <= kViewMax && capped.size() > kViewMax / 2 && capped.rfind("V1.0.3000 - d\n", 0) == 0);
        CHECK(capped.back() == '\n' && capped.find("1.0.1 - d") == std::string::npos);
    }

    // --- asset addresses are GitHub's only ------------------------------------------------------------------------------------
    {
        CHECK(isGithubAssetUrl("https://github.com/Cubays/cubays-terminal/releases/download/v1.0.0/terminal-1.0.0.zip"));
        CHECK(isGithubAssetUrl("https://GitHub.com/a/b/releases/download/v1/x.zip"));                         // host without case
        CHECK(isGithubAssetUrl("https://raw.githubusercontent.com/a/b/v1/x") && isGithubAssetUrl("https://objects.githubusercontent.com/x"));
        CHECK(isGithubAssetUrl("https://release-assets.githubusercontent.com/github-production-release-asset/1?x=y"));
        CHECK(!isGithubAssetUrl("http://github.com/a/b/x.zip"));                                              // https only
        CHECK(!isGithubAssetUrl("https://evil.example/a/b/releases/download/v1/x.zip"));
        CHECK(!isGithubAssetUrl("https://github.com.evil.example/x") && !isGithubAssetUrl("https://evilgithub.com/x"));
        CHECK(!isGithubAssetUrl("https://githubusercontent.com/x") && !isGithubAssetUrl("https://x.githubusercontent.com/x"));   // only the named hosts
        CHECK(!isGithubAssetUrl("https://github.com@evil.example/x") && !isGithubAssetUrl("https://user:pw@github.com/x"));
        CHECK(!isGithubAssetUrl("https://github.com:8443/x") && !isGithubAssetUrl("https://github.com\\@evil.example/x"));
        CHECK(!isGithubAssetUrl("https://github.com") && !isGithubAssetUrl("https://github.com?x=/") && !isGithubAssetUrl("https://github.com#/x"));
        CHECK(!isGithubAssetUrl("") && !isGithubAssetUrl("https://") && !isGithubAssetUrl("github.com/a/b") && !isGithubAssetUrl("https://github.com./x"));
        // a release answer (from GitHub, or from a mirror when GitHub was out) keeps the assets on GitHub's hosts and drops the rest
        Release r;
        CHECK(parseRelease(parsed(R"({"tag_name":"v1.0.0","assets":[
              {"name":"a.zip","browser_download_url":"https://github.com/o/r/releases/download/v1.0.0/a.zip","size":1},
              {"name":"b.zip","browser_download_url":"https://evil.example/b.zip","size":1},
              {"name":"c.zip","browser_download_url":"https://github.com.evil.example/c.zip","size":1},
              {"name":"d.zip","browser_download_url":"http://github.com/o/r/d.zip","size":1}]})"), r));
        CHECK(r.assets.size() == 1 && r.assets[0].name == "a.zip");
        // a name with a path in it would write the download outside the updates folder: not an asset
        CHECK(parseRelease(parsed(R"({"tag_name":"v1.0.0","assets":[
              {"name":"..\\..\\evil.zip","browser_download_url":"https://github.com/o/r/releases/download/v1.0.0/a.zip"},
              {"name":"sub/evil.zip","browser_download_url":"https://github.com/o/r/releases/download/v1.0.0/b.zip"},
              {"name":"..","browser_download_url":"https://github.com/o/r/releases/download/v1.0.0/c.zip"},
              {"name":"ok-1.0.0.zip","browser_download_url":"https://github.com/o/r/releases/download/v1.0.0/ok-1.0.0.zip"}]})"), r));
        CHECK(r.assets.size() == 1 && r.assets[0].name == "ok-1.0.0.zip");
        CHECK(isSafeAssetName("terminal-1.0.0.zip") && isSafeAssetName("Cubays-Setup-1.0.0.exe.sha256"));
        CHECK(!isSafeAssetName("") && !isSafeAssetName("a/b") && !isSafeAssetName("a\\b") && !isSafeAssetName("..") && !isSafeAssetName("con.zip"));
        CHECK(!isSafeAssetName("a:b.zip") && !isSafeAssetName(std::string(201, 'a')));
        // the state file is read the same way: a planted entry with a foreign address loses the asset
        State st;
        CHECK(parseState(R"({"format":1,"lastCheck":1,"repos":{"o/r":{"etag":"e","release":{"tag_name":"v1.0.0","assets":[
              {"name":"a.zip","browser_download_url":"https://evil.example/a.zip","size":1}]}}}})", st));
        CHECK(st.repos.count("o/r") == 1 && st.repos["o/r"].release.assets.empty());
        // with the repo named, an asset of another repo on GitHub itself is refused too (a mirror's answer names any address)
        CHECK(isGithubAssetUrl("https://github.com/Cubays/cubays-terminal/releases/download/v1.0.0/t.zip", "Cubays/cubays-terminal"));
        CHECK(isGithubAssetUrl("https://github.com/cubays/CUBAYS-terminal/releases/download/v1.0.0/t.zip", "Cubays/cubays-terminal"));   // case does not matter
        CHECK(!isGithubAssetUrl("https://github.com/evil/other/releases/download/v1.0.0/t.zip", "Cubays/cubays-terminal"));
        CHECK(!isGithubAssetUrl("https://github.com/Cubays/cubays-terminal-evil/releases/download/v1/t.zip", "Cubays/cubays-terminal"));   // not a prefix of the name
        CHECK(!isGithubAssetUrl("https://github.com/Cubays/cubays-terminal/archive/v1.0.0.zip", "Cubays/cubays-terminal"));   // a release download only
        CHECK(!isGithubAssetUrl("https://raw.githubusercontent.com/Cubays/cubays-terminal/v1/t.zip", "Cubays/cubays-terminal"));
        CHECK(isGithubAssetUrl("https://raw.githubusercontent.com/evil/other/v1/t.zip"));                      // no repo named: GitHub's hosts only
        CHECK(parseRelease(parsed(R"({"tag_name":"v1.0.0","assets":[
              {"name":"a.zip","browser_download_url":"https://github.com/o/r/releases/download/v1.0.0/a.zip"},
              {"name":"b.zip","browser_download_url":"https://github.com/evil/other/releases/download/v1.0.0/b.zip"}]})"), r, "O/R"));
        CHECK(r.assets.size() == 1 && r.assets[0].name == "a.zip");
        std::vector<Release> list;
        CHECK(parseReleaseList(parsed(R"([{"tag_name":"v1.0.0","assets":[
              {"name":"b.zip","browser_download_url":"https://github.com/evil/other/releases/download/v1.0.0/b.zip"}]}])"), list, "o/r"));
        CHECK(list.size() == 1 && list[0].assets.empty());
        CHECK(parseState(R"({"format":1,"lastCheck":1,"repos":{"o/r":{"etag":"e","release":{"tag_name":"v1.0.0","assets":[
              {"name":"a.zip","browser_download_url":"https://github.com/evil/other/releases/download/v1.0.0/a.zip","size":1},
              {"name":"b.zip","browser_download_url":"https://github.com/o/r/releases/download/v1.0.0/b.zip","size":1}]}}}})", st));
        CHECK(st.repos["o/r"].release.assets.size() == 1 && st.repos["o/r"].release.assets[0].name == "b.zip");
    }

    // --- which metadata answer counts, and what may be kept ---------------------------------------------------------------------
    {
        // candidate 0 is GitHub, 1.. are the mirrors; `script[i]` is what candidate i answers; `asked` records the order
        auto walk = [](std::vector<MetaTry> script, std::vector<size_t>& asked) {
            return metaAnswer(script.size(), [&](size_t i) { asked.push_back(i); return script[i]; });
        };
        std::vector<size_t> asked;
        CHECK(walk({ { 200, false }, { 200, false } }, asked) == 0 && asked == std::vector<size_t>{ 0 });         // GitHub answered: no mirror asked
        asked.clear();
        CHECK(walk({ { 404, false }, { 200, false } }, asked) == 0 && asked.size() == 1);                        // GitHub's 404 is GitHub's own
        asked.clear();
        CHECK(walk({ { 304, false }, { 200, false } }, asked) == 0 && asked.size() == 1);
        asked.clear();
        CHECK(walk({ { 403, false }, { 200, false } }, asked) == 0 && asked.size() == 1);                        // a rate limit too
        asked.clear();
        CHECK(walk({ { 0, false }, { 200, false }, { 200, false } }, asked) == 1 && asked == (std::vector<size_t>{ 0, 1 }));   // no answer: the first mirror
        asked.clear();
        CHECK(walk({ { 503, false }, { 404, false }, { 200, false } }, asked) == 2 && asked.size() == 3);       // a mirror counts only with a 200
        asked.clear();
        CHECK(walk({ { 0, false }, { 500, false }, { 404, false } }, asked) == 0 && asked.size() == 3);         // no mirror answered: GitHub's own (none)
        asked.clear();
        CHECK(walk({ { 0, false } }, asked) == 0 && asked.size() == 1);                                           // no mirrors at all
        asked.clear();
        CHECK(walk({ { 0, true }, { 200, false } }, asked) == 0 && asked.size() == 1);                           // cancelled: the walk stops
        asked.clear();
        CHECK(walk({ { 502, false }, { 0, true }, { 200, false } }, asked) == 1 && asked.size() == 2);
        CHECK(metaAnswer(0, [](size_t) { return MetaTry{}; }) == 0);
        // only GitHub's own answer is kept
        CHECK(mayCacheMetaAnswer(0));
        CHECK(!mayCacheMetaAnswer(1) && !mayCacheMetaAnswer(2) && !mayCacheMetaAnswer(7));
    }

    // --- the automatic install decision: mode, core, the mod's own switch, package, target ------------------------------------------
    {
        Asset pkg, sum, unsafe;
        pkg.name = "terminal-1.0.1.zip";
        sum.name = "terminal-1.0.1.zip.sha256";
        unsafe.name = "..\\evil.zip";
        const AutoTarget L = AutoTarget::Latest, F = AutoTarget::FixesOnly;
        CHECK(autoInstallTakes(Mode::Install, L, false, true, pkg, sum, "1.0.0", "1.0.1"));
        CHECK(autoInstallTakes(Mode::Install, F, false, true, pkg, sum, "1.0.0", "1.0.1"));                // a fix inside 1.0
        CHECK(!autoInstallTakes(Mode::Install, F, false, true, pkg, sum, "1.0.0", "1.1.0"));               // a new minor: only notified
        CHECK(autoInstallTakes(Mode::Install, L, false, true, pkg, sum, "1.0.0", "2.0.0"));
        CHECK(!autoInstallTakes(Mode::Notify, L, false, true, pkg, sum, "1.0.0", "1.0.1"));                // the global mode decides
        CHECK(!autoInstallTakes(Mode::Off, L, false, true, pkg, sum, "1.0.0", "1.0.1"));
        CHECK(!autoInstallTakes(Mode::Install, L, false, false, pkg, sum, "1.0.0", "1.0.1"));              // the mod's switch is off
        CHECK(!autoInstallTakes(Mode::Install, L, true, true, pkg, sum, "1.0.0", "1.0.1"));                // the core is only ever notified
        CHECK(!autoInstallTakes(Mode::Install, L, false, true, Asset{}, sum, "1.0.0", "1.0.1"));           // no package
        CHECK(!autoInstallTakes(Mode::Install, L, false, true, pkg, Asset{}, "1.0.0", "1.0.1"));           // no .sha256
        CHECK(!autoInstallTakes(Mode::Install, L, false, true, unsafe, sum, "1.0.0", "1.0.1"));            // a name that is not a file name
        CHECK(!autoInstallTakes(Mode::Install, L, false, true, pkg, sum, "1.0.1", "1.0.1"));               // not newer
        CHECK(!autoInstallTakes(Mode::Install, L, false, true, pkg, sum, "1.0.2", "1.0.1"));
        CHECK(!autoInstallTakes(Mode::Install, L, false, true, pkg, sum, "banana", "1.0.1"));              // cannot be ranked
    }

    // --- the install popup, the cancelled notice, the downgrade that turns the switch off -----------------------------------------
    {
        InstallingText t = installingText("Terminal", Phase::Download, 0, 0, false, false);
        CHECK(t.title == "Cubays updates" && t.line == "Installing update for Terminal\xE2\x80\xA6" && t.detail == "Downloading\xE2\x80\xA6" && t.fraction < 0);
        t = installingText("Terminal", Phase::Download, 450, 1000, false, false);
        CHECK(t.detail == "Downloading\xE2\x80\xA6 45%" && t.fraction > 0.449f && t.fraction < 0.451f);
        t = installingText("Terminal", Phase::Download, 5000, 1000, false, false);                          // more than announced: full, never above
        CHECK(t.fraction == 1.f && t.detail == "Downloading\xE2\x80\xA6 100%");
        t = installingText("Terminal", Phase::Download, 0, 1000, false, false);
        CHECK(t.fraction == 0.f && t.detail == "Downloading\xE2\x80\xA6 0%");
        t = installingText("Terminal", Phase::Stage, 1000, 1000, false, false);
        CHECK(t.detail == "Unpacking\xE2\x80\xA6" && t.fraction == 1.f);
        t = installingText("Terminal", Phase::Download, 450, 1000, true, false);
        CHECK(t.detail == "Cancelling\xE2\x80\xA6" && t.fraction < 0 && t.line == "Installing update for Terminal\xE2\x80\xA6");
        t = installingText("\xE7\xBB\x88\xE7\xAB\xAF", Phase::Download, 450, 1000, false, true);
        CHECK(t.title == "Cubays \xE6\x9B\xB4\xE6\x96\xB0");
        CHECK(t.line == "\xE6\xAD\xA3\xE5\x9C\xA8\xE5\xAE\x89\xE8\xA3\x85 \xE7\xBB\x88\xE7\xAB\xAF \xE7\x9A\x84\xE6\x9B\xB4\xE6\x96\xB0\xE2\x80\xA6");   // 正在安装 终端 的更新…
        CHECK(t.detail == "\xE6\xAD\xA3\xE5\x9C\xA8\xE4\xB8\x8B\xE8\xBD\xBD\xE2\x80\xA6 45%");
        CHECK(installingText("X", Phase::Stage, 0, 0, false, true).detail == "\xE6\xAD\xA3\xE5\x9C\xA8\xE8\xA7\xA3\xE5\x8E\x8B\xE2\x80\xA6");

        AutoInstallSummary s;
        s.cancelled = true;
        NoticeText n = autoInstallNotice(s, false);
        CHECK(n.lines.size() == 1 && n.lines[0] == "Automatic update cancelled." && !n.failure);
        CHECK(autoInstallNotice(s, true).lines[0] == "\xE5\xB7\xB2\xE5\x8F\x96\xE6\xB6\x88\xE8\x87\xAA\xE5\x8A\xA8\xE6\x9B\xB4\xE6\x96\xB0\xE3\x80\x82");
        s.staged = { "Terminal 1.0.1" };                     // one finished before Cancel: it stays staged, and the notice says so
        n = autoInstallNotice(s, false);
        CHECK(n.lines.size() == 3 && n.lines[0] == "Automatic update cancelled." && n.lines[2] == "Terminal 1.0.1");
        s.cancelled = false;
        CHECK(autoInstallNotice(s, false).lines[0] != "Automatic update cancelled.");

        const Question mod = downgradeQuestion("Terminal", "1.2.0", "1.0.0", false, true);
        CHECK(mod.text.find("Auto update for this mod will be turned off") != std::string::npos);
        CHECK(mod.text.find("may not be understood") != std::string::npos && mod.cancel == "Cancel");
        CHECK(downgradeQuestion("Terminal", "1.2.0", "1.0.0", false, false).text.find("Auto update") == std::string::npos);
        CHECK(downgradeQuestion("Cubays", "1.2.0", "1.0.0", false).text.find("Auto update") == std::string::npos);        // the core has no switch
        const Question zmod = downgradeQuestion("Terminal", "1.2.0", "1.0.0", true, true);
        CHECK(zmod.text.find("\xE8\x87\xAA\xE5\x8A\xA8\xE6\x9B\xB4\xE6\x96\xB0") != std::string::npos);        // 自动更新
    }

    printf("update selftest: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
