#include <windows.h>
#include <string>
#include "cubase.h"
#include "runtime.h"
#include "watchdog.h"

namespace preview {

static int g_uiLang = 0; // 0 = English, 9 = Chinese (matches Cubase language indices)
static void (*g_modExitWake)() = nullptr;

void setUiLanguageCode(int lang) { g_uiLang = lang; }
void setModExitWake(void (*fn)()) { g_modExitWake = fn; }

} // namespace preview

namespace cucu {

namespace {
thread_local int g_modDepth = 0;
} // namespace

HMODULE selfModule() { return GetModuleHandleW(nullptr); }
bool onUiThread() { return true; }

ModCall::ModCall(const std::string*) : prev_(nullptr) { ++g_modDepth; }
ModCall::~ModCall()
{
    if (--g_modDepth == 0 && preview::g_modExitWake) preview::g_modExitWake();
}
bool inModCall() { return g_modDepth > 0; }

// No fault isolation in the preview: a mod bug stops in the debugger at its own site.
bool callGuarded(const std::string* owner, const char*, GuardedFn fn, void* ctx, bool)
{
    if (!owner) { fn(ctx); return true; }
    ModCall mc(owner);
    fn(ctx);
    return true;
}

HMODULE faultedImage(const std::string&) { return nullptr; }   // no faults in the preview (childview guardOwner)

namespace watchdog {
std::string describe(const void*) { return {}; }
} // namespace watchdog

namespace cb {

long faultFilterOuter() { return EXCEPTION_EXECUTE_HANDLER; }   // no UpdateHandler in the preview

const int8_t* sceneRoleOffsets(int* count)
{
    if (count) *count = 0;
    return nullptr;
}

int sceneState(SceneState& out)
{
    out = SceneState{};
    return 0;
}

int uiLanguage()
{
    return preview::g_uiLang;
}

bool activeProjectWindow(void*& hwnd) { hwnd = nullptr; return false; }
} // namespace cb
} // namespace cucu
