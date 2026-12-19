#pragma once
// Pure decision helpers for core services cubays.exp.color and cubays.exp.color_popup (no Cubase / Win32).
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace cucu::colorlogic {

// 64-bit Steinberg GTK::Color <-> 0xAARRGGBB (16-bit per channel, upper byte carries 8-bit sRGB).
uint64_t argbToGtkColor(uint32_t argb);
uint32_t gtkColorToArgb(uint64_t gtkColor);

// Picker model write plan (tags 4/5/6 = H/S/V, 1/2/3 = R/G/B, optional 7 = was, 8 = now).
struct PickerTagWrite {
    int     tag = 0;
    int32_t value = 0;
};

struct PickerModelPlan {
    PickerTagWrite writes[8]{};
    int            count = 0;
    bool           hueActive = false;
    bool           satActive = false;
};

PickerModelPlan planPickerModelWrite(uint32_t argb, int h, int s, int v, bool updateWas);

// Popup controller classification & apply path (values match CuColorPopupKind).
enum class PopupKind : int32_t {
    None   = 0,
    Apply  = 1,
    Track  = 2,
    Event  = 3,
    Select = 4,
};

PopupKind classifyEntryByVtable(const void* vtable, const void* applyVt, const void* trackVt,
                                const void* eventVt, const void* selectVt);

enum class ApplyPath {
    None,
    ApplyIndex,
    SetIndexRaisingMax,
    SetIndex,
};

ApplyPath applyPathOfEntry(PopupKind kind);
bool      shouldRaiseIndexMax(bool wasAppended, int32_t slotIndex, int32_t currentMax);
int32_t   raisedIndexMax(int32_t slotIndex, int32_t paletteCount);
bool      shouldRaiseMaxOnOpen(int32_t paletteCount, int32_t currentMax);

// Palette identity & name comparison.
bool popupPaletteMatchesActive(const void* popupPalette, const void* activePalette);
bool paletteNamesEqualAscii(std::string_view a, std::string_view b);

// Undo / delete-remap invariants.
size_t  copyUtf16Truncated(std::u16string_view src, char16_t* dst, size_t cap);
// Copies at most cap - 1 bytes of `src` and a NUL; a cut never splits a UTF-8 code point (the partial one is dropped).
// Returns the bytes copied. Nothing is written when `dst` is null or `cap` is 0.
size_t  copyUtf8Truncated(std::string_view src, char* dst, size_t cap);
bool    slotMatchesExpected(uint32_t currentArgb, std::u16string_view currentName,
                            uint32_t expectedArgb, std::u16string_view expectedName);
int32_t remapIndexAfterDelete(int32_t oldIdx, int32_t deletedSlot);
int32_t insertIndexForUndoDelete(int32_t savedSlotIdx, int32_t currentPaletteCount);
bool    canRemoveSlotAt(int32_t slotIdx, int32_t currentPaletteCount);
bool    canReplaceSlotAt(int32_t slotIdx, int32_t currentPaletteCount);

// UI::View node viewport geometry for popup swatch / useDefault hit-testing.
struct DipRect {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
};

DipRect intersectRect(const DipRect& a, const DipRect& b);
bool    rectContains(const DipRect& r, int32_t x, int32_t y);
bool    clientPxToDip(int32_t pxX, int32_t pxY, int32_t clientW, int32_t clientH,
                      int32_t winDipW, int32_t winDipH, int32_t& outDipX, int32_t& outDipY);
DipRect computeNodeViewport(int32_t parentOrigX, int32_t parentOrigY,
                            const int32_t frame[4], const int32_t bounds[4],
                            const DipRect& parentClip,
                            int32_t& outChildOrigX, int32_t& outChildOrigY);

// Fixed cross-service teardown order (disarm callbacks -> restore previews -> detach watchers -> release handles).
struct TeardownEnv {
    std::function<void(const std::string&, bool)> disarmPopupCallbacks;
    std::function<void(const std::string&, bool)> restorePreviews;
    std::function<void(const std::string&, bool)> detachWatchers;
    std::function<void(const std::string&, bool)> releasePopupsAndPickers;
};

void runTeardownOwner(const TeardownEnv& env, const std::string& owner, bool faulted);

} // namespace cucu::colorlogic
