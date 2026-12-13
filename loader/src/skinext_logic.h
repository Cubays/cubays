#pragma once
// Pure XML template-extension logic for skinext (no Windows / Cubase dependencies, offline-tested).
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
#include <cubays/cubays.h>

namespace cucu::skinext::logic {

constexpr int kOk          =  0;
constexpr int kBadArg      = -1;
constexpr int kNoTemplate  = -2;
constexpr int kNoAnchor    = -3;
constexpr int kMergeFailed = -4;
constexpr int kUnavailable = -5;

struct ExtSpec {
    int         handle = 0;
    int         ownerOrder = 0;     // lower runs first (core = -1, mods in load order)
    std::string owner;
    std::string anchor;
    int32_t     where = CU_SKIN_AFTER;
    std::string xml;
};

struct SkipInfo {
    int handle = 0;
    int code = 0;
};

struct ComposeResult {
    bool                 ok = false;
    std::string          xml;       // "<skin>\n<template name=\"copyName\" ...>...</template>\n</skin>\n"
    std::vector<int>     applied;
    std::vector<SkipInfo> skipped;
};

bool validTemplateName(const char* name);
bool validAnchor(const char* anchor);
bool validXmlFragment(const char* xml);
bool validViewName(std::string_view owner, const char* name);

bool isWellFormedXml(std::string_view xml);
bool isWellFormedFragment(std::string_view xml);

// Lists every <template name="..."> declared in a skin XML file (skipping XML comments).
std::vector<std::string> scanTemplateNames(std::string_view skinXml);

// Extracts "<template name=\"...\" ...>...</template>" from a skin XML file, or "" if absent.
std::string extractTemplate(std::string_view skinXml, std::string_view name);

// Renames the opening <template name="from" ...> tag to name="to".
bool renameTemplate(std::string& tmpl, std::string_view from, std::string_view to);

// Copy name format: "cubays.<Template>.<n>".
std::string copyTemplateName(std::string_view templateName, uint64_t generation);

// Applies one extension to a single <template ...>...</template> string.
// Returns kOk (0) or negative error code (kBadArg, kNoAnchor, kMergeFailed). On failure `tmpl` is unchanged.
int applyOne(std::string& tmpl, std::string_view anchor, int32_t where, std::string_view xml);

// Composes `exts` in (ownerOrder, handle) order onto `baseXml`, skipping extensions whose anchor
// is missing or whose result is malformed, renames to `copyName`, and wraps in <skin>...</skin>.
ComposeResult compose(const std::string& baseXml, std::string_view templateName,
                      std::string_view copyName, const std::vector<ExtSpec>& exts);

// Named-view factory slot table (pure state machine, offline-tested).
// Each slot corresponds to a fixed static thunk passed to Cubase's UIWizard::registerNamedView.
constexpr int kMaxViewSlots = 64;

enum class ViewRegOutcome {
    Ok,
    BadArg,
    AlreadyActive,
    PreviouslyRetired,
    SlotLimit,
    RetiredOnBindFail,
};

struct ViewSlot {
    bool              occupied = false;   // permanently bound in Cubase's named-view table
    bool              burned = false;     // Cubase returned false (name clash) or faulted; slot retired for session
    bool              active = false;     // currently owned by a live mod
    int               handle = 0;
    std::string       name;
    std::string       owner;
    CuSkinViewFactory fn = nullptr;
    void*             user = nullptr;
};

struct ViewSlotTable {
    std::array<ViewSlot, kMaxViewSlots> slots{};
    int nextHandle = 1;

    // Registers (or reuses an inactive, unburned slot for) `name`.
    // When binding a new name, calls `bindInHost(slot)` which returns true iff Cubase inserted a new entry.
    // On false (duplicate name clash where Cubase overwrites its table entry, or a fault), the slot is
    // permanently retired (occupied + burned + inactive) so two names never share one thunk slot and later
    // attempts for the clashing name also fail.
    int registerView(const std::string& owner, const char* name, CuSkinViewFactory fn, void* user,
                     const std::function<bool(int slot)>& bindInHost,
                     int* slotOut = nullptr, ViewRegOutcome* outcomeOut = nullptr);
    bool unregisterView(const std::string& owner, int handle, std::string* nameOut = nullptr);
    void deactivateOwner(const std::string& owner);
    void deactivateAll();
    bool copyActive(int slot, std::string& ownerOut, std::string& nameOut,
                    CuSkinViewFactory& fnOut, void*& userOut) const;
};

// Intrusive stack of active UIWizard::createViewFromNode calls on the UI thread (no heap allocation,
// safe inside plain SEH __try/__finally frames). Lets a declined named-view factory mark only its own
// enclosing createViewFromNode call across nested skinCreateView invocations so that node is omitted.
struct DeclinedNodeFrame {
    const void*        node = nullptr;
    bool               declined = false;
    DeclinedNodeFrame* prev = nullptr;
};

struct DeclinedNodeStack {
    DeclinedNodeFrame* top = nullptr;

    void push(DeclinedNodeFrame& frame, const void* node) noexcept;
    bool markDeclined(const void* node) noexcept;
    bool pop(DeclinedNodeFrame& frame) noexcept;
    void clear() noexcept;
};

} // namespace cucu::skinext::logic
