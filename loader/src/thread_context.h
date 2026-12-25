#pragma once

// Reading the context of a thread we have suspended, without waiting for a thread the scheduler starves. Shared by the
// code freeze (hooks.cpp) and by MinHook's (third_party/minhook/src/hook.c), so it is plain C.
//
// GetThreadContext on a suspended thread returns only after that thread has had the CPU once, to park itself. A graphics
// driver keeps about 100 threads at idle priority in Cubase, and on a busy machine each of them waits seconds for that.
// So a low-priority thread is raised for exactly this one read. Its suspension is already pending then: at the high
// priority it runs the kernel's parking step, not its own code (at most the instant until a running thread notices).

#include <windows.h>

// GetThreadContext for a thread the caller has suspended. `thread` needs THREAD_GET_CONTEXT and
// THREAD_QUERY_LIMITED_INFORMATION. Result and last error are GetThreadContext's.
// - Only the values that can be set back are raised. Normal and higher stay untouched (setting the priority of an audio
//   thread takes its MMCSS boost away), and so does a thread in background mode (-4 is not accepted by SetThreadPriority).
// - The right to set the priority comes from a handle of its own: asked for in the caller's enumeration, it would drop a
//   thread that refuses it from the list, and that thread would keep running.
// - A thread that cannot be raised is read all the same, as slowly as the scheduler makes it.
// Allocates nothing and takes no user-mode lock: other threads are suspended while it runs.
static __inline BOOL cuGetSuspendedContext(HANDLE thread, CONTEXT* ctx)
{
    const int old = GetThreadPriority(thread);
    HANDLE own = NULL;
    BOOL raised = FALSE, ok = FALSE;
    DWORD err = ERROR_SUCCESS;

    if (old == THREAD_PRIORITY_BELOW_NORMAL || old == THREAD_PRIORITY_LOWEST || old == THREAD_PRIORITY_IDLE)
        own = OpenThread(THREAD_SET_LIMITED_INFORMATION, FALSE, GetThreadId(thread));
    if (own) raised = SetThreadPriority(own, THREAD_PRIORITY_TIME_CRITICAL);
    __try {
        ok = GetThreadContext(thread, ctx);
        if (!ok) err = GetLastError();
    } __finally {
        if (raised) SetThreadPriority(own, old);
        if (own) CloseHandle(own);
    }
    if (!ok) SetLastError(err);
    return ok;
}
