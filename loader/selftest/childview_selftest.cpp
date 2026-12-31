// Offline selftest of childview_logic.h: what a finished write of window-rects.json leaves in memory (own keys, keys changed
// while the write ran, other processes' keys, a failed write, two writes in a row), which window is the active project's, and
// when a close the core makes waits for the window's own dialog. No Cubase. Exit code 0 = all passed.
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include "childview_logic.h"

using cucu::childview::chooseProjectWindow;
using cucu::childview::CloseState;
using cucu::childview::coreCloseWaits;
using cucu::childview::takeOverWrite;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

using Rects = std::map<std::string, std::string>;
using Keys = std::set<std::string>;

// One Cubase process around the takeover: its view, its pending keys, and the write in flight.
struct Process {
    Rects rects, written, read;
    Keys pending;

    void put(const std::string& k, const std::string& v)     // as putRect: the same value again is no change
    {
        auto it = rects.find(k);
        if (it != rects.end() && it->second == v) return;
        rects[k] = v;
        pending.insert(k);
    }
    void start()                                             // the job takes the pending values
    {
        written.clear();
        for (const std::string& k : pending) written[k] = rects[k];
    }
    void finish(Rects& file, bool ok = true)                 // the worker reads the file, writes it, the result is taken over
    {
        read = file;
        if (ok) for (auto& [k, v] : written) file[k] = v;
        takeOverWrite(ok, written, read, rects, pending);
    }
};

int main()
{
    // 1. a key this process wrote keeps the value it wrote
    {
        Rects file{ { "a", "old" } };
        Process p{ file };
        p.put("a", "new");
        p.put("b", "first");                                 // not in the file yet
        p.start();
        p.finish(file);
        CHECK(p.rects["a"] == "new");
        CHECK(p.rects["b"] == "first");
        CHECK(p.pending.empty());
        CHECK(file["a"] == "new" && file["b"] == "first");
    }
    // 2. a key changed again while the write ran keeps the newer value and stays pending
    {
        Rects file{ { "a", "old" }, { "b", "old" } };
        Process p{ file };
        p.put("a", "new");
        p.start();
        p.put("a", "newer");
        p.put("b", "newer");                                 // not part of the running write
        p.finish(file);
        CHECK(p.rects["a"] == "newer");
        CHECK(p.rects["b"] == "newer");
        CHECK((p.pending == Keys{ "a", "b" }));
        p.start();
        p.finish(file);
        CHECK(p.rects["a"] == "newer" && p.rects["b"] == "newer");
        CHECK(file["a"] == "newer" && file["b"] == "newer");
        CHECK(p.pending.empty());
    }
    // 3. a key only another Cubase process changed takes the file's value
    {
        Rects file{ { "other", "old" } };
        Process p{ file };
        file["other"] = "theirs";
        file["added"] = "theirs";
        p.put("mine", "new");
        p.start();
        p.finish(file);
        CHECK(p.rects["other"] == "theirs");
        CHECK(p.rects["added"] == "theirs");
        CHECK(p.rects["mine"] == "new");
        CHECK(p.pending.empty());
    }
    // 4. a failed write changes nothing and leaves every key pending
    {
        Rects file{ { "a", "old" }, { "other", "old" } };
        Process p{ file };
        file["other"] = "theirs";
        p.put("a", "new");
        p.put("b", "new");
        p.start();
        const Rects before = p.rects;
        p.finish(file, false);
        CHECK(p.rects == before);
        CHECK((p.pending == Keys{ "a", "b" }));
    }
    // two writes in a row of the same key: the view never steps back
    {
        Rects file{ { "a", "place0" } };
        Process p{ file };
        p.put("a", "place1");
        p.start();
        p.finish(file);
        CHECK(p.rects["a"] == "place1");
        p.put("a", "place2");
        p.start();
        p.finish(file);
        CHECK(p.rects["a"] == "place2");
        CHECK(file["a"] == "place2");
        CHECK(p.pending.empty());
        p.put("a", "place1");                                // moved back: a change, to be written
        CHECK(p.pending.count("a") == 1);
    }

    // the active project's window: Cubase's answer counts, not what is in front or on top
    {
        const std::vector<int> all{ 10, 20 };                          // 10 = the project just left, still on top and active
        CHECK(chooseProjectWindow(true, 20, all, 10) == 20);
        CHECK(chooseProjectWindow(true, 20, all, 99) == 20);           // Cubase's progress window is the active one
        CHECK(chooseProjectWindow(true, 20, { 10 }, 10) == 20);        // only the old one has a zone canvas
        CHECK(chooseProjectWindow(true, 0, all, 10) == 0);             // just being opened: no window yet, never the old one
        CHECK(chooseProjectWindow(false, 0, all, 20) == 20);           // not told: the active one, else the topmost
        CHECK(chooseProjectWindow(false, 0, all, 99) == 10);
        CHECK(chooseProjectWindow(false, 0, {}, 99) == 0);
        CHECK(chooseProjectWindow(true, 10, { 10 }, 99) == 10);        // one project: the same either way
        CHECK(chooseProjectWindow(false, 0, { 10 }, 99) == 10);
    }

    // a core close waits only for a dialog or menu of the window's own { enabled, disabledByUs, onScreen, ownsPopup, ownsOpen }
    {
        CHECK(!coreCloseWaits(CloseState{ false, false, true, false, false }));   // disabled by Cubase's progress window, nothing of its own open
        CHECK(coreCloseWaits(CloseState{ false, false, true, true, true }));      // its own dialog
        CHECK(coreCloseWaits(CloseState{ false, true, true, true, true }));       // its own dialog under a prompt of Cubase's
        CHECK(coreCloseWaits(CloseState{ false, false, true, false, true }));     // a dialog behind a helper window, or not shown yet
        CHECK(coreCloseWaits(CloseState{ false, false, false, false, false }));   // minimised or hidden: its dialog is hidden with it
        CHECK(!coreCloseWaits(CloseState{ false, true, true, false, false }));    // only a prompt of Cubase's
        CHECK(!coreCloseWaits(CloseState{ false, true, false, false, false }));
        CHECK(!coreCloseWaits(CloseState{ true, false, true, true, true }));      // enabled: a modeless window of it is no dialog to wait for
        CHECK(!coreCloseWaits(CloseState{ true, false, true, false, false }));
    }

    std::printf("childview selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
