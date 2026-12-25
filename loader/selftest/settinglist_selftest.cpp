// Offline selftest of the settings page's additions of 1.3.0 (settinglist.h): the options a mod supplies while it runs and
// a button that runs once at a time. No Cubase. Exit code 0 = all passed.
#include <cstdio>
#include <deque>
#include <functional>
#include "settinglist.h"

using namespace cucu::settinglist;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testOptions()
{
    std::vector<Option> out{ { "old", "old" } };
    CHECK(take(nullptr, 0, out) && out.empty());                       // none: the page shows the "empty" text
    const CuSettingOption two[] = { { "a b.png", "A" }, { "ab.png", "A" } };
    CHECK(take(two, 2, out) && out.size() == 2);                       // blanks count, two may have the same label
    CHECK(out[1] == (Option{ "ab.png", "A" }));

    CHECK(!take(two, -1, out));
    CHECK(!take(nullptr, 1, out));
    const CuSettingOption twice[] = { { "a", "A" }, { "a", "B" } };
    CHECK(!take(twice, 2, out));
    const CuSettingOption bad[] = { { "", "A" }, { "a", "" }, { nullptr, "A" }, { "a", nullptr } };
    for (const CuSettingOption& b : bad) CHECK(!take(&b, 1, out));

    const std::string fits(CU_SETTINGS_MAX_TEXT, 'x'), tooLong = fits + "x";
    const CuSettingOption f{ fits.c_str(), "A" }, t{ tooLong.c_str(), "A" };
    CHECK(take(&f, 1, out));
    CHECK(!take(&t, 1, out));

    std::vector<std::string> names;
    for (int i = 0; i <= CU_SETTINGS_MAX_OPTIONS; ++i) names.push_back(std::to_string(i));
    std::vector<CuSettingOption> many;
    for (const std::string& n : names) many.push_back({ n.c_str(), n.c_str() });
    CHECK(take(many.data(), CU_SETTINGS_MAX_OPTIONS, out) && out.size() == CU_SETTINGS_MAX_OPTIONS);
    CHECK(!take(many.data(), CU_SETTINGS_MAX_OPTIONS + 1, out));
}

static void testPresses()
{
    int first = 0, second = 0;                                         // two loads of the mod
    Presses p;
    CHECK(p.begin("mod", &first));
    CHECK(!p.begin("mod", &first));                                    // clicked again while its file dialog is open
    CHECK(p.begin("other", &first));                                   // another mod is not held up
    p.end("mod", &first);
    CHECK(p.begin("mod", &first));
    CHECK(p.begin("mod", &second));                                    // reloaded: the lost one does not block it
    p.end("mod", &first);                                              // and its late end does not free the new one
    CHECK(!p.begin("mod", &second));
    p.forget("mod");
    CHECK(p.begin("mod", &second));
}

// The core's queue: it stands still while a mod's code runs (runtime.cpp drain).
struct Loop {
    std::deque<std::function<void()>> tasks;
    int inMod = 0;
    void post(std::function<void()> t) { tasks.push_back(std::move(t)); }
    void drain()
    {
        while (!inMod && !tasks.empty()) {
            auto t = std::move(tasks.front());
            tasks.pop_front();
            t();
        }
    }
};

// The page is open twice (Settings > Mods, the Mods tab). While the dialog one button opened is up, the other page's button is
// clicked: that click is dropped, it does not wait for the dialog to close.
static void testClickWhileDialogIsOpen()
{
    Loop loop;
    Presses presses;
    int image = 0, dialogs = 0, resets = 0, dropped = 0;
    std::function<void()> click;
    const auto dialog = [&] {                                          // the mod's callback: a file dialog pumps messages
        ++loop.inMod;
        if (++dialogs == 1) {
            click();
            loop.drain();
        }
        --loop.inMod;
    };
    click = [&] {
        for (int value : { 1, 0 })                                     // the push and its release
            if (!clickButton(value, [&] { loop.post([&] { ++resets; }); },
                             [&] { return pressOnce(presses, "mod", &image, [&](auto task) { loop.post(std::move(task)); }, dialog); }))
                ++dropped;
    };
    click();
    loop.drain();
    CHECK(dialogs == 1 && dropped == 1 && resets == 2);
    click();                                                           // the dialog is closed: the next click counts again
    loop.drain();
    CHECK(dialogs == 2 && dropped == 1 && resets == 3);
}

int main()
{
    testOptions();
    testPresses();
    testClickWhileDialogIsOpen();
    std::printf("settinglist selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
