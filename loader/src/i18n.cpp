#include <windows.h>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include "cubase.h"
#include "hooks.h"
#include "i18n.h"
#include "log.h"
#include "runtime.h"
#include "symbols.h"

namespace cucu::i18n {

namespace {

// Translator::translate(this, const char16_t* context, const char16_t* key) -> const char16_t*
// (0x3A86020): two nested hash maps of FStrings, returns the key itself when nothing matches.
using TranslateFn = const char16_t* (__fastcall*)(void* self, const char16_t* context, const char16_t* key);
TranslateFn g_orig = nullptr;
bool g_ready = false;
std::atomic<void*> g_translator{ nullptr };

constexpr char16_t kPrefix[] = u"cubays:";
constexpr size_t kPrefixLen = sizeof(kPrefix) / sizeof(char16_t) - 1;

LoaderMutex g_lock;                                 // the hook may run on any thread
std::map<std::u16string, std::u16string> g_text;   // key -> text; insert-only, so c_str() stays valid

std::u16string toU16(const std::string& s)
{
    std::wstring w = widen(s);
    return std::u16string(w.begin(), w.end());
}

const char16_t* sehTranslate(TranslateFn fn, void* tr, const char16_t* key)
{
    __try { return fn(tr, u"", key); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

const char16_t* __fastcall hkTranslate(void* self, const char16_t* context, const char16_t* key)
{
    if (self && !g_translator.load(std::memory_order_relaxed))
        g_translator.store(self, std::memory_order_relaxed);
    if (key) {
        size_t i = 0;
        while (i < kPrefixLen && key[i] == kPrefix[i]) ++i;
        if (i == kPrefixLen) {
            std::lock_guard<LoaderMutex> l(g_lock);
            auto it = g_text.find(key);
            if (it != g_text.end()) return it->second.c_str();
        }
    }
    return g_orig(self, context, key);
}

} // namespace

bool start()
{
    uintptr_t t = sym::get("Translator::translate");
    if (!t) { CU_LOGW("i18n: Translator::translate not found - template text stays ASCII"); return false; }
    g_ready = hooks::install(t, (void*)&hkTranslate, (void**)&g_orig, "Translator::translate");
    return g_ready;
}

bool ready() { return g_ready; }

const char* uiLanguage()
{
    if (!g_ready) return "en";
    // Match Cubase's configured UI language (same source as style.cpp fonts); fall back
    // to Windows UI language only when Localization::getLanguage is unmapped.
    // Cubase requires a restart to switch UI language, so cache once resolved.
    static int cachedZh = -1;
    if (cachedZh < 0) {
        int lang = cb::uiLanguage();
        if (lang >= 0) cachedZh = (lang == 9) ? 1 : 0;
        else return (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE) ? "zh" : "en";
    }
    return cachedZh ? "zh" : "en";
}

std::string key(const std::string& utf8)
{
    uint64_t h = 1469598103934665603ull;            // FNV-1a: same text, same key, every run
    for (unsigned char c : utf8) { h ^= c; h *= 1099511628211ull; }
    char k[32];
    snprintf(k, sizeof k, "cubays:%016llx", (unsigned long long)h);
    std::lock_guard<LoaderMutex> l(g_lock);
    g_text.emplace(toU16(k), toU16(utf8));
    return k;
}

std::wstring cubaseTranslate(const wchar_t* englishKey)
{
    if (!englishKey || !*englishKey) return {};
    TranslateFn fn = g_orig ? g_orig : sym::fn<TranslateFn>("Translator::translate");
    if (!fn) return englishKey;
    void* tr = nullptr;
    if (auto pp = reinterpret_cast<void**>(sym::get("gTranslator")))
        hooks::safeCopy(pp, &tr, sizeof tr);
    if (!tr) tr = g_translator.load(std::memory_order_relaxed);
    if (!tr) return englishKey;
    const char16_t* out = sehTranslate(fn, tr, reinterpret_cast<const char16_t*>(englishKey));
    return (out && *out) ? std::wstring(reinterpret_cast<const wchar_t*>(out)) : std::wstring(englishKey);
}

} // namespace cucu::i18n
