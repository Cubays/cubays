#pragma once
// Pure parts of the Edit History API (undo.cpp): the entry table with its per-mod byte accounting and tombstones, the
// open-group levels and which of them a boundary force-closes, the end / abort decisions, the .pdata spans of Cubase's
// undo / redo functions, and UTF-8 titles. No Cubase, no Windows calls: the core selftest (loader/selftest) runs them
// offline.
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace cucu::undologic {

// ------------------------------------------------------------------ rows
// When a row was made, in seconds of the local day. Cubase keeps the local time plus `timezone` (_get_timezone: UTC minus local
// time, seconds), so what it keeps is negative in the first hours of a day east of UTC.
inline int localSecondOfDay(int32_t kept, long timezone)
{
    constexpr int64_t kDay = 24 * 60 * 60;
    return static_cast<int>(((int64_t(kept) - timezone) % kDay + kDay) % kDay);
}

// ------------------------------------------------------------------ entries
// One accepted undoPush. Lives from the push until Cubase destroys its target (deletingDtor); a tombstone (alive false)
// keeps the record so the target still finds it, but no mod code is called for it again.
struct Entry {
    uint64_t id = 0;
    std::string modId;
    int modGen = 0;
    uintptr_t modModule = 0;
    void* data = nullptr;              // core copy (copyBytes > 0), the mod's opaque pointer, or null
    size_t size = 0;                   // what undoFn / redoFn / freeFn get
    size_t copyBytes = 0;              // bytes of the core copy still counted for the mod (0: no core copy left)
    void* undoFn = nullptr;
    void* redoFn = nullptr;
    void* freeFn = nullptr;
    void* ownerIum = nullptr;          // the IUndoManager it was pushed to (never addRef'd)
    bool alive = true;
    bool armed = true;                 // freeFn may run (false: the push failed, or a fault took it)
    bool tombLogged = false;
};

// What leaves an entry when its payload is let go: the caller runs freeFn (when set) on the UI thread, then frees the
// core copy (when copyBytes > 0). Byte accounting has already dropped copyBytes.
struct Payload {
    uint64_t id = 0;
    std::string modId;
    int modGen = 0;
    uintptr_t modModule = 0;
    void* data = nullptr;
    size_t size = 0;
    size_t copyBytes = 0;
    void* freeFn = nullptr;            // null: do not call
    bool work() const { return freeFn || copyBytes; }
};

class Table {
public:
    // The limits a push must stay within (cubays.h CU_UNDO_DATA_MAX / CU_UNDO_MOD_TOTAL_MAX).
    Table(size_t entryMax, size_t modTotalMax) : entryMax_(entryMax), modTotalMax_(modTotalMax) {}
    // A core copy of `size` bytes fits for mod `modId` (size 0: always). Checked without overflow.
    bool fits(const std::string& modId, size_t size) const;
    // Adds an entry (id assigned, copyBytes counted); 0 when it does not fit.
    uint64_t add(Entry e);
    Entry* find(uint64_t id);
    // A failed push: freeFn never runs for it (the core copy is still freed when the target goes).
    void disarm(uint64_t id);
    // The target went (deletingDtor): the record leaves. A live armed entry hands out freeFn, any entry its core copy.
    bool remove(uint64_t id, Payload* out);
    // Tombstone: the record stays, its payload leaves; freeFn only when `withFree` and the entry was live and armed.
    bool release(uint64_t id, bool withFree, Payload* out);
    // Live entries of a mod (any generation when gen < 0), or of a manager.
    std::vector<uint64_t> liveOf(const std::string& modId, int gen = -1) const;
    std::vector<uint64_t> liveOfIum(const void* ium) const;
    std::vector<uint64_t> live() const;
    size_t bytes(const std::string& modId) const;
    size_t size() const { return entries_.size(); }

    // Payloads whose target went off the UI thread, waiting for the UI thread.
    void defer(Payload p) { pending_.push_back(std::move(p)); }
    std::vector<Payload> takePending(const std::string& modId);   // "" = all
    size_t pendingCount() const { return pending_.size(); }

private:
    void drop(Entry& e, Payload* out, bool withFree);
    size_t entryMax_, modTotalMax_;
    uint64_t next_ = 1;
    std::map<uint64_t, Entry> entries_;
    std::map<std::string, size_t> bytes_;
    std::vector<Payload> pending_;
};

// ------------------------------------------------------------------ open groups
// One undoGroupBegin of a mod still open. `openedAtModDepth`: the loader's mod-call depth at the begin (0: from the
// mod's own window procedure or hook, outside any callMod); `openedSp` / `openedFn`: the outermost frame of the mod's
// own code that led to the begin (its stack pointer at its calls, and the function it runs). That frame is still running
// while a walk of the stack meets it again: a nested message loop inside it, not a later call from the same place.
struct Level {
    int openedAtModDepth = 0;
    uintptr_t openedSp = 0;            // 0: unknown (never live)
    uintptr_t openedFn = 0;
};

// One frame of a stack walk: its stack pointer at the call it is in, the function it runs (start of the function's
// primary .pdata chunk; the return address itself for a frame without unwind data), and the image it is in.
struct Frame {
    uintptr_t sp = 0;
    uintptr_t fn = 0;
    uintptr_t image = 0;
};

// A mod call returned to `depthNow`: how many innermost levels it leaves behind (opened deeper than that).
size_t exitedTail(const std::vector<Level>& levels, int depthNow);
// A sweep (posted check, UI tick, project change) at mod-call depth `depthNow`: how many innermost levels are leaked.
// A level opened inside a mod call is leaked once the depth fell below it; one opened outside any (depth 0) once its
// opener's frame is gone (`live` answers that for a level).
template <class Live> size_t leakedTail(const std::vector<Level>& levels, int depthNow, Live live)
{
    size_t n = 0;
    for (size_t i = levels.size(); i-- > 0;) {
        const Level& l = levels[i];
        bool leaked = l.openedAtModDepth > 0 ? depthNow < l.openedAtModDepth : !live(l);
        if (!leaked) break;
        ++n;
    }
    return n;
}
// The opener's frame is among `frames` (innermost first) of a walk now.
bool frameLive(const Level& l, const Frame* frames, size_t n);
// At undoGroupBegin, `frames` (innermost first, the core's own first): the outermost frame of the unbroken run of
// `image`'s frames that starts at the first one of them. False when none is in `image`.
bool openerFrame(const Frame* frames, size_t n, uintptr_t image, Level& l);

// A manager whose project is gone: only core's own references keep it (refcount <= references the core holds).
inline bool orphaned(int32_t refcount, int coreRefs) { return coreRefs > 0 && refcount <= coreRefs; }

// undoGroupEnd at Cubase's depth `mgrDepth` (the level being closed included) with `targets` absorbed.
enum class EndPlan { Inner, DiscardEmpty, Commit, CommitFallback };
EndPlan endPlan(int mgrDepth, int targets, bool nameValid);

// undoGroupAbort with the mod's depth and Cubase's (the level being closed included).
enum class AbortPlan {
    NestedClose,      // close only this level (endGroup(NULL)), CU_UNDO_FAILED
    DiscardEmpty,     // nothing absorbed: endGroup(NULL), CU_UNDO_OK
    Discard,          // rollback 0, every target the aborting mod's: clear, endGroup(NULL), CU_UNDO_OK
    CommitFallback,   // rollback 0 with a Cubase or other mod's target: commit under the mod's name, CU_UNDO_FAILED
    Rollback,         // rollback != 0: undo the targets, then discard (or commit under the mod's name if that fails)
};
AbortPlan abortPlan(int modDepth, int mgrDepth, int targets, bool rollback, bool allOwnTargets);

// ------------------------------------------------------------------ .pdata spans
// x64 RUNTIME_FUNCTION (image-relative) and a reader of the image's bytes (unwind info).
struct RuntimeFunction { uint32_t begin, end, unwind; };
using ReadFn = bool (*)(void* ctx, uint32_t rva, void* out, size_t n);
struct Span { uint32_t begin, end; };
// The function a (possibly chained) .pdata chunk belongs to: follows UNW_FLAG_CHAININFO to the primary entry's begin.
// 0 when the unwind info is unreadable or the chain does not end within 32 steps.
uint32_t chainRoot(const RuntimeFunction& f, ReadFn read, void* ctx);
// Every chunk whose chain ends at one of `roots` (Cubase splits a function into several chunks, hot / cold parts too).
std::vector<Span> collectSpans(const RuntimeFunction* table, size_t n, const uint32_t* roots, size_t nRoots, ReadFn read,
                               void* ctx);
bool inSpans(const std::vector<Span>& spans, uint32_t rva);

// ------------------------------------------------------------------ titles
// Strict UTF-8 -> UTF-16 (no overlong forms, surrogates or code points past U+10FFFF). False on bad input.
bool utf8ToUtf16(const char* s, size_t maxBytes, std::u16string& out);

} // namespace cucu::undologic
