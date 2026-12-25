#include "kept_walk.h"

#include <windows.h>

namespace cucu::kept {

namespace {

uint64_t g_count = 0, g_now = 0;
int      g_depth = 0;
HHOOK    g_sent = nullptr, g_posted = nullptr;

// Whatever a message does, a track can be gone after it.
LRESULT CALLBACK onMessage(int code, WPARAM w, LPARAM l)
{
    g_now = 0;
    return CallNextHookEx(nullptr, code, w, l);
}

void begin()
{
    if (g_depth++) return;
    g_sent = SetWindowsHookExW(WH_CALLWNDPROC, onMessage, nullptr, GetCurrentThreadId());
    g_posted = SetWindowsHookExW(WH_GETMESSAGE, onMessage, nullptr, GetCurrentThreadId());
    g_now = g_sent && g_posted ? ++g_count : 0;
}

void finish()
{
    if (--g_depth) return;
    g_now = 0;
    for (HHOOK* h : { &g_sent, &g_posted }) {
        if (*h) UnhookWindowsHookEx(*h);
        *h = nullptr;
    }
}

} // namespace

void together(void (*fn)(void*), void* ctx)
{
    begin();
    __try { fn(ctx); }
    __finally { finish(); }
}

void end() { g_now = 0; }
uint64_t now() { return g_now; }

} // namespace cucu::kept
