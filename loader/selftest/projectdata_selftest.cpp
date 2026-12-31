// Offline selftest of the per-project data logic (projectdata_logic.cpp): keys, JSON, the file formats, paths, the
// identity decision (same / moved / renamed / copied) and the atomic write. No Cubase. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include "projectdata_logic.h"

using namespace cucu::pdata;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// A fake disk for decide(): files that exist, local records, id files per folder.
struct Disk {
    std::set<std::wstring> files;                       // lower-case not needed: tests use exact names
    std::map<std::string, std::wstring> metas;          // id -> last seen path
    std::map<std::wstring, IdFile> idFiles;             // folder -> id file
    Probe probe()
    {
        Probe p;
        p.fileExists = [this](const std::wstring& f) {
            for (const auto& x : files) if (samePath(x, f)) return true;
            return false;
        };
        p.meta = [this](const std::string& id, Meta& m) {
            auto it = metas.find(id);
            if (it == metas.end()) return false;
            m.path = it->second;
            return true;
        };
        p.idFile = [this](const std::wstring& dir, IdFile& f) {
            for (const auto& [d, v] : idFiles) if (samePath(d, dir)) { f = v; return true; }
            return false;
        };
        return p;
    }
};

int main()
{
    const std::string A = "0123456789abcdef0123456789abcdef", B = "fedcba9876543210fedcba9876543210";

    // Keys, ids, mod ids.
    {
        CHECK(validKey("tabs") && validKey("a.b_c-D9") && validKey(std::string(kKeyMax, 'k')));
        CHECK(!validKey("") && !validKey(std::string(kKeyMax + 1, 'k')) && !validKey("a b") && !validKey("a/b")
              && !validKey("\xE4\xB8\xAD") && !validKey("a\\b") && !validKey("a:b"));
        CHECK(validId(A) && !validId("0123") && !validId("0123456789ABCDEF0123456789ABCDEF") && !validId(A + "0"));
        CHECK(validModId("terminal") && validModId("insert-rack") && !validModId("") && !validModId(".x")
              && !validModId("a\\b") && !validModId("a/b"));
        // The installer's set: upper case allowed, starts alphanumeric, no trailing dot, no device name.
        CHECK(validModId("Up") && validModId("My.Mod_2") && !validModId("-x") && !validModId("x.") && !validModId("con")
              && !validModId("Lpt1.x") && validModId("console"));
        CHECK(isTemplatePath(L"C:\\Users\\u\\AppData\\Roaming\\Steinberg\\Cubase 16_64\\Project Templates\\T.cpr") &&
              isTemplatePath(L"C:\\x\\project templates\\Rec\\T.cpr") && !isTemplatePath(L"E:\\Songs\\Templates\\T.cpr") &&
              !isTemplatePath(L"E:\\Project Templates.cpr") && !isTemplatePath(L"T.cpr"));
        CHECK(sharedFilePath(L"E:\\P", "My.Mod") == L"E:\\P\\Cubays\\my.mod.json" &&
              localFilePath(L"E:\\D", A, "My.Mod") == L"E:\\D\\projects\\" + wide(A) + L"\\my.mod.json");
        std::string n1 = newId(), n2 = newId();
        CHECK(validId(n1) && validId(n2) && n1 != n2);
    }

    // JSON validation.
    {
        CHECK(validJson("1") && validJson(" -0.5e+3 ") && validJson("\"x\"") && validJson("true") && validJson("null"));
        CHECK(validJson("{\"a\":[1,2,{\"b\":null}],\"c\":\"\\u00e4\\n\"}") && validJson("[]") && validJson("{}"));
        CHECK(validJson("\"\xE4\xB8\xAD\""));                         // UTF-8 inside a string
        CHECK(!validJson("") && !validJson("   ") && !validJson("{") && !validJson("[1,]") && !validJson("{\"a\":1,}"));
        CHECK(!validJson("01") && !validJson("1.") && !validJson(".5") && !validJson("tru") && !validJson("nul"));
        CHECK(!validJson("1 2") && !validJson("{a:1}") && !validJson("'x'") && !validJson("\"a\nb\""));
        CHECK(!validJson("\"\\x\"") && !validJson("\"\\u12\"") && !validJson("\"\xFF\""));
        std::string deep(kDepthMax, '['), deepEnd(kDepthMax, ']');
        CHECK(validJson(deep + deepEnd));
        CHECK(!validJson("[" + deep + deepEnd + "]"));
        RawObject d{ { "k", deep + deepEnd } }, b1, b2, b3;          // a value at the cap still loads inside a file's levels
        RawObject wrapped{ { "projects", "{\"0\":" + writeObject(d) + "}" } };
        CHECK(parseObject(writeObject(wrapped), b1) && parseObject(b1["projects"], b2) && parseObject(b2["0"], b3) &&
              b3["k"] == deep + deepEnd);
    }

    // Raw objects keep each value's text.
    {
        RawObject o;
        CHECK(parseObject(" { \"tabs\" : [ {\"dir\":\"C:\\\\x\"} ] , \"n\":1.50 } ", o));
        CHECK(o.size() == 2 && o["tabs"] == "[ {\"dir\":\"C:\\\\x\"} ]" && o["n"] == "1.50");
        CHECK(!parseObject("[1]", o) && !parseObject("{\"a\":}", o) && !parseObject("1", o));
        RawObject r;
        CHECK(parseObject(writeObject(o), r) && r == o);
        CHECK(parseObject(writeObject({}), r) && r.empty());
        std::string s;
        CHECK(unquote("\"a\\\"b\\\\c\\u00e4\\ud83d\\ude00\"", s) && s == "a\"b\\c\xC3\xA4\xF0\x9F\x98\x80");
        CHECK(unquote(quote("x\"\\\n\t\x01y"), s) && s == "x\"\\\n\t\x01y");
        CHECK(!unquote("x", s) && !unquote("\"\\q\"", s) && !unquote("\"\\", s));
        RawObject k{ { "ab", "1" } };
        CHECK(setSize(k) == std::string("{\"ab\":1}").size() + 1);
    }

    // Id file: one id per file name, names case-insensitive, bad entries skipped.
    {
        IdFile f;
        CHECK(parseIdFile("{\"format\":1,\"projects\":{\"My Song.cpr\":\"" + A + "\",\"bad.cpr\":\"xyz\",\"n.cpr\":3}}", f));
        CHECK(f.size() == 1 && f[0].name == L"My Song.cpr" && f[0].id == A);
        CHECK(findName(f, L"my song.CPR") && !findName(f, L"other.cpr"));
        setName(f, L"MY SONG.cpr", B);
        CHECK(f.size() == 1 && f[0].id == B && f[0].name == L"MY SONG.cpr");
        setName(f, L"\x4E2D\x6587.cpr", A);
        IdFile g;
        CHECK(parseIdFile(writeIdFile(f), g) && g.size() == 2 && findName(g, L"\x4E2D\x6587.cpr")->id == A);
        CHECK(removeName(g, L"my song.cpr") && g.size() == 1 && !removeName(g, L"none.cpr"));
        CHECK(!parseIdFile("not json", g) && parseIdFile("{\"format\":1}", g) && g.empty());
    }

    // Shared and local files, meta.
    {
        SharedFile s;
        s[A] = RawObject{ { "k", "[1,2]" } };
        s[B] = RawObject{ { "x", "\"y\"" }, { "z", "{}" } };
        SharedFile t;
        CHECK(parseSharedFile(writeSharedFile(s), t) && t == s);
        CHECK(parseSharedFile(writeSharedFile({}), t) && t.empty());
        // A newer writer's fields and a section that is not an object survive a rewrite of ours.
        SharedFile u;
        CHECK(parseSharedFile("{\"format\":2,\"note\":{\"by\":\"x\"},\"projects\":{\"" + A + "\":{\"k\":1},\"" + B +
                              "\":[1,2]}}", u));
        CHECK(u.size() == 1 && u.raw.size() == 1 && u.raw[B] == "[1,2]" && u.top.size() == 2 && !u.none());
        u[A]["k"] = "2";
        u.erase(A);
        SharedFile v;
        CHECK(parseSharedFile(writeSharedFile(u), v) && v.empty() && v.raw[B] == "[1,2]" && v.top["format"] == "2" &&
              v.top["note"] == "{\"by\":\"x\"}" && !v.none());
        u[B] = RawObject{ { "n", "3" } };                              // ours replaces a kept section of the same id
        CHECK(parseSharedFile(writeSharedFile(u), v) && v.size() == 1 && v[B]["n"] == "3" && v.raw.empty());
        CHECK(!parseSharedFile("{\"projects\":[1]}", v));
        RawObject l{ { "tabs", "[{\"dir\":\"E:\\\\a\"}]" } }, m;
        CHECK(parseLocalFile(writeLocalFile(l), m) && m == l);
        Meta mt{ L"E:\\Songs\\\x4E2D\\a.cpr" }, mr;
        CHECK(parseMeta(writeMeta(mt), mr) && mr.path == mt.path);
        CHECK(!parseMeta("{\"format\":1}", mr));
    }

    // Paths.
    {
        CHECK(samePath(L"E:\\A\\b.cpr", L"e:/a/B.CPR") && samePath(L"E:\\A\\", L"E:\\a") && !samePath(L"E:\\A", L"E:\\AB"));
        CHECK(parentOf(L"E:\\Songs\\x.cpr") == L"E:\\Songs" && parentOf(L"E:\\x.cpr") == L"E:\\" && leafOf(L"E:/S/x.cpr") == L"x.cpr");
        CHECK(isProjectFile(L"E:\\a\\b.CPR") && isProjectFile(L"b.npr") && !isProjectFile(L"b.bak") && !isProjectFile(L"E:\\a\\b")
              && !isProjectFile(L".cpr"));
        CHECK(idFilePath(L"E:\\S") == L"E:\\S\\Cubays\\project-id.json");
        CHECK(sharedFilePath(L"E:\\S\\", "terminal") == L"E:\\S\\Cubays\\terminal.json");
        CHECK(localFilePath(L"C:\\D", A, "terminal") == L"C:\\D\\projects\\" + wide(A) + L"\\terminal.json");
        CHECK(metaPath(L"C:\\D", A) == L"C:\\D\\projects\\" + wide(A) + L"\\project.json");
    }

    // Identity decisions.
    {
        const std::wstring P = L"E:\\Songs\\Song\\song.cpr", D = L"E:\\Songs\\Song";
        // No id file entry, no orphan: none.
        {
            Disk d; d.files = { P };
            CHECK(decide(P, {}, d.probe()).kind == Kind::None);
        }
        // Seen here before: same.
        {
            Disk d; d.files = { P }; d.metas[A] = P;
            IdFile ids{ { L"song.cpr", A } };
            Decision r = decide(P, ids, d.probe());
            CHECK(r.kind == Kind::Same && r.id == A && !r.renamed);
        }
        // Never seen on this machine (sent by someone, or the local record deleted): adopted.
        {
            Disk d; d.files = { P };
            Decision r = decide(P, { { L"SONG.CPR", A } }, d.probe());
            CHECK(r.kind == Kind::Adopted && r.id == A);
        }
        // Folder moved: last seen path is gone.
        {
            Disk d; d.files = { P }; d.metas[A] = L"D:\\Old\\Song\\song.cpr";
            Decision r = decide(P, { { L"song.cpr", A } }, d.probe());
            CHECK(r.kind == Kind::Moved && r.id == A);
        }
        // Folder copied (Explorer): the old place still holds the id: copied.
        {
            Disk d; d.files = { P, L"D:\\Old\\Song\\song.cpr" }; d.metas[A] = L"D:\\Old\\Song\\song.cpr";
            d.idFiles[L"D:\\Old\\Song"] = { { L"song.cpr", A } };
            Decision r = decide(P, { { L"song.cpr", A } }, d.probe());
            CHECK(r.kind == Kind::Copied && r.id == A);
        }
        // The old place still has a file of that name but its id file says another id (it was replaced): moved.
        {
            Disk d; d.files = { P, L"D:\\Old\\Song\\song.cpr" }; d.metas[A] = L"D:\\Old\\Song\\song.cpr";
            d.idFiles[L"D:\\Old\\Song"] = { { L"song.cpr", B } };
            CHECK(decide(P, { { L"song.cpr", A } }, d.probe()).kind == Kind::Moved);
        }
        // Renamed while closed: the one entry whose file is gone.
        {
            Disk d; d.files = { L"E:\\Songs\\Song\\new.cpr", L"E:\\Songs\\Song\\other.cpr" };
            d.metas[A] = P;
            IdFile ids{ { L"song.cpr", A }, { L"other.cpr", B } };
            Decision r = decide(L"E:\\Songs\\Song\\new.cpr", ids, d.probe());
            CHECK(r.kind == Kind::Moved && r.id == A && r.renamed && r.oldName == L"song.cpr");
        }
        // Renamed and the folder moved too.
        {
            Disk d; d.files = { L"F:\\X\\new.cpr" }; d.metas[A] = P;
            Decision r = decide(L"F:\\X\\new.cpr", { { L"song.cpr", A } }, d.probe());
            CHECK(r.kind == Kind::Moved && r.renamed && r.id == A);
        }
        // Two entries whose files are gone: no telling which, none.
        {
            Disk d; d.files = { L"E:\\Songs\\Song\\new.cpr" };
            IdFile ids{ { L"a.cpr", A }, { L"b.cpr", B } };
            CHECK(decide(L"E:\\Songs\\Song\\new.cpr", ids, d.probe()).kind == Kind::None);
        }
        // A copied folder whose project file was renamed in the copy: copied.
        {
            Disk d; d.files = { L"F:\\Copy\\new.cpr", P }; d.metas[A] = P; d.idFiles[D] = { { L"song.cpr", A } };
            Decision r = decide(L"F:\\Copy\\new.cpr", { { L"song.cpr", A } }, d.probe());
            CHECK(r.kind == Kind::Copied && r.renamed && r.id == A);
        }
    }

    // Which project writes leave the active project's file as it is.
    {
        const std::wstring a = L"E:\\Songs\\Song\\a.cpr", b = L"E:\\Songs\\b.cpr", t = L"E:\\Project Templates\\t.cpr";
        CHECK(keepsActiveFile(L"E:\\Songs\\Song\\a.bak", a, false) && keepsActiveFile(L"E:\\x\\A-01.BAK", {}, false));   // auto save
        CHECK(keepsActiveFile(b, a, true) && keepsActiveFile(t, a, false));
        CHECK(!keepsActiveFile(b, a, false) && !keepsActiveFile(a, a, false));               // Save As, Save
        CHECK(!keepsActiveFile(L"e:/songs/song/A.CPR", a, true) && !keepsActiveFile(t, t, false));
        CHECK(!keepsActiveFile(b, {}, true) && !keepsActiveFile({}, a, true) && !keepsActiveFile(L"E:\\Songs\\b", a, true));
    }

    // Atomic write in a temp folder.
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring dir = join(tmp, L"cubays-pd-selftest-" + std::to_wstring(GetCurrentProcessId()));
        std::wstring f = join(join(dir, L"a\\b"), L"x.json");
        CHECK(writeAtomic(f, "{\"v\":1}"));
        std::string got;
        CHECK(readFile(f, got) && got == "{\"v\":1}");
        CHECK(writeAtomic(f, "{\"v\":2}") && readFile(f, got) && got == "{\"v\":2}");
        CHECK(!fileExists(f + L".tmp" + std::to_wstring(GetCurrentProcessId())));
        // A file held open without delete sharing cannot be replaced: the write fails and the old content stays.
        HANDLE h = CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        CHECK(!writeAtomic(f, "{\"v\":3}"));
        CloseHandle(h);
        CHECK(readFile(f, got) && got == "{\"v\":2}");
        CHECK(!fileExists(f + L".tmp" + std::to_wstring(GetCurrentProcessId())));
        CHECK(writeAtomic(f, "\xEF\xBB\xBF{}") && readFile(f, got) && got == "{}");   // a BOM is dropped on read
        CHECK(removeFile(f) && !fileExists(f) && removeFile(f) && !readFile(f, got));
        RemoveDirectoryW(join(dir, L"a\\b").c_str());
        RemoveDirectoryW(join(dir, L"a").c_str());
        RemoveDirectoryW(dir.c_str());
    }

    std::printf("projectdata selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
