// The Cubase side of cubays.exp.commands: GCommandManager's categories and their commands. A macro is a command of the category
// "Macro" that holds others.
#include <windows.h>
#include "cubase.h"
#include "hooks.h"
#include "keycmd_logic.h"
#include "log.h"
#include "service_checks.h"
#include "service_commands_host.h"
#include "symbols.h"

namespace cucu::service::commands {
namespace {

struct Offsets {
    int32_t icm, bindings, categories, iterator, next, count, at;
    int32_t catName, catShown, catCommands, category, name, shown, steps, stepsSize;
    int32_t key, keyCategory, keyName, buffer, flags;
    int32_t execute, canExecute, canExecuteMacro, front;
} O;
void* g_manager = nullptr;                          // a static object of Cubase
uintptr_t g_desktop = 0;                            // where the pointer to the UDesktop is
uintptr_t g_category = 0, g_command = 0, g_macro = 0, g_list = 0;   // vtables

template <class F> bool guarded(const char* what, F&& f)
{
    using T = std::remove_reference_t<F>;
    if (runGuarded([](void* p) { (*static_cast<T*>(p))(); }, (void*)&f)) return true;
    CU_LOGE("cubays.exp.commands: Cubase faulted in %s", what);
    return false;
}

uintptr_t typeOf(void* object) { return object ? cb::at<uintptr_t>(object, 0) : 0; }

std::string text(void* object, int32_t offset)
{
    void* s = static_cast<char*>(object) + offset;
    const char* buffer = cb::at<const char*>(s, O.buffer);
    const uint32_t flags = cb::at<uint32_t>(s, O.flags), length = flags & 0x3FFFFFFF;
    if (buffer && length && !(flags & 0x40000000))
        if (const std::string_view bytes(buffer, length); isUtf8(bytes)) return std::string(bytes);
    return cb::fstringText(s);
}

template <class F> bool eachItem(void* list, F&& f)              // f answers false to end it
{
    void* it = typeOf(list) == g_list ? cb::vcall<void*>(list, O.iterator) : nullptr;
    if (!it) return false;
    while (void* item = cb::vcall<void*>(it, O.next))
        if (!f(item)) break;
    cb::vcall<void>(it, 0, 1);                      // its deleting destructor
    return true;
}

// Cubase has no other kinds; one it gets later is not touched.
bool commandAt(void* object, Command& out)
{
    const uintptr_t type = typeOf(object);
    if (type != g_command && type != g_macro) return false;
    out = { object, type == g_macro, text(object, O.category), text(object, O.name) };
    return true;
}

} // namespace

bool resolveHost(std::string& why)
{
    constexpr SlotNeed<Offsets> kSlots[] = {
        { &Offsets::execute, "ICommandManager.vslot.execute", ".?AVGCommandManager@Steinberg@@", 0x20, "GCommandManager::execute" },
        { &Offsets::canExecute, "GCommand.vslot.canExecute", ".?AVGCommand@Steinberg@@", 0, "GCommand::canExecute" },
        { &Offsets::canExecuteMacro, "GCommand.vslot.canExecute", ".?AVGMacroCommand@Steinberg@@", 0, "GMacroCommand::canExecute" },
    };
    const struct { const char* name; int32_t* to; } fields[] = {
        { "CommandManager.icm", &O.icm }, { "CommandManager.bindings", &O.bindings }, { "CommandManager.categories", &O.categories },
        { "CmLinkedList.vslot.newIterator", &O.iterator }, { "CmIterator.vslot.next", &O.next },
        { "CmContainer.vslot.count", &O.count }, { "CmOrderedArray.vslot.at", &O.at },
        { "GCommandCategory.name", &O.catName }, { "GCommandCategory.display", &O.catShown }, { "GCommandCategory.commands", &O.catCommands },
        { "GCommand.category", &O.category }, { "GCommand.name", &O.name }, { "GCommand.display", &O.shown },
        { "GMacroCommand.commands", &O.steps }, { "GMacroCommand.bytes", &O.stepsSize },
        { "GKeyCommand.key", &O.key }, { "GKeyCommand.category", &O.keyCategory }, { "GKeyCommand.name", &O.keyName },
        { "FString.buffer", &O.buffer }, { "FString.flags", &O.flags }, { "UDesktop.frontWindow", &O.front },
    };
    for (const auto& f : fields)
        if (!requireOff(f.name, *f.to, why, true)) return false;
    if (!resolveSlots(O, kSlots, why)) return false;

    g_desktop = sym::get("gDesktop");
    if (!g_desktop) { why = "gDesktop not found"; return false; }
    const uintptr_t at = sym::get("gCommandManager");
    if (!at || !hooks::safeCopy(reinterpret_cast<const void*>(at), &g_manager, sizeof g_manager) || !g_manager) { why = "gCommandManager not found"; return false; }
    const std::vector<uintptr_t> types = hooks::vtablesOf(std::vector<std::pair<std::string, uint32_t>>{
        { ".?AVGCommandManager@Steinberg@@", 0 }, { ".?AVGCommandManager@Steinberg@@", (uint32_t)O.icm }, { ".?AVCmOrderedArray@Steinberg@@", 0 },
        { ".?AVCmLinkedList@Steinberg@@", 0 }, { ".?AVGCommandCategory@Steinberg@@", 0 }, { ".?AVGCommand@Steinberg@@", 0 }, { ".?AVGMacroCommand@Steinberg@@", 0 } });
    const int32_t held[] = { 0, O.icm, O.bindings, O.categories };
    for (size_t i = 0; i < std::size(held); ++i) {
        uintptr_t is = 0;
        if (!types[i] || !hooks::safeCopy(static_cast<char*>(g_manager) + held[i], &is, sizeof is) || is != types[i]) {
            why = "the command manager is not laid out as on this build";
            return false;
        }
    }
    g_list = types[3], g_category = types[4], g_command = types[5], g_macro = types[6];
    return checkVtable(g_list, O.iterator, "CmLinkedList", why) && checkVtable(types[2], O.at, "CmOrderedArray", why) && checkVtable(g_category, 0, "GCommandCategory", why);
}

bool eachCommand(const std::function<bool(const Command&, const std::function<Shown()>&)>& each)
{
    bool whole = false;
    return guarded("the list of its commands", [&] {
        whole = eachItem(static_cast<char*>(g_manager) + O.categories, [&](void* category) {
            if (typeOf(category) != g_category) return true;
            bool on = true;
            eachItem(static_cast<char*>(category) + O.catCommands, [&](void* object) {
                Command c;
                if (commandAt(object, c)) on = each(c, [&] { return Shown{ text(category, O.catShown), text(object, O.shown) }; });
                return on;
            });
            return on;
        });
    }) && whole;
}

bool stepsOf(const Command& macro, const std::function<bool(const Command&, const std::function<Shown()>&)>& each)
{
    return guarded("the commands of a macro", [&] {
        void* const* steps = cb::at<void* const*>(macro.object, O.steps);
        const uint64_t count = steps ? cb::at<uint64_t>(macro.object, O.stepsSize) / sizeof(void*) : 0;
        for (uint64_t i = 0; i < count; ++i) {
            Command c;
            if (commandAt(steps[i], c) && !each(c, [&] { return Shown{ {}, text(steps[i], O.shown) }; })) return;
        }
    });
}

std::vector<std::pair<std::string, std::string>> keyBindings()
{
    std::vector<std::pair<std::string, std::string>> out;
    guarded("its key commands", [&] {
        void* all = static_cast<char*>(g_manager) + O.bindings;
        for (int i = 0, n = cb::vcall<int>(all, O.count); i < n; ++i)
            if (void* k = cb::vcall<void*>(all, O.at, i))
                out.emplace_back(text(k, O.keyCategory) + '\n' + text(k, O.keyName), keycmd::keyText(cb::at<uint32_t>(k, O.key)));
    });
    return out;
}

int wouldTake(const Command& c)
{
    int answer = -1;
    guarded("asking whether a command can run", [&] { answer = cb::vcall<uint8_t>(c.object, O.canExecute, (void*)nullptr) != 0; });
    return answer;
}

std::vector<Window> openWindows()
{
    std::vector<Window> out;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND w, LPARAM to) -> BOOL {
        wchar_t title[256]{};
        if (IsWindowVisible(w) && (GetWindowLongW(w, GWL_STYLE) & WS_CAPTION) == WS_CAPTION && GetWindowTextW(w, title, 256))
            reinterpret_cast<std::vector<Window>*>(to)->push_back({ w, narrow(title) });
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;
}

std::string frontWindow()
{
    wchar_t title[256]{};
    guarded("which window is in front", [&] {
        void* desktop = cb::at<void*>(reinterpret_cast<void*>(g_desktop), 0);
        const auto inner = desktop ? static_cast<HWND>(cb::windowHandle(cb::at<void*>(desktop, O.front))) : nullptr;
        if (inner) GetWindowTextW(GetAncestor(inner, GA_ROOT), title, 256);
    });
    return narrow(title);
}

int execute(const Command& c)
{
    return (int)cb::vcall<unsigned long long>(static_cast<char*>(g_manager) + O.icm, O.execute, c.object, 0);
}

uint64_t clockMs() { return GetTickCount64(); }

} // namespace cucu::service::commands
