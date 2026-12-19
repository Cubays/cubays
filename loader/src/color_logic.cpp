#include "color_logic.h"

#include <algorithm>
#include <cstring>

namespace cucu::colorlogic {

uint64_t argbToGtkColor(uint32_t argb)
{
    const uint64_t r = (argb >> 16) & 0xFFu;
    const uint64_t g = (argb >> 8) & 0xFFu;
    const uint64_t b = argb & 0xFFu;
    const uint64_t a = (argb >> 24) & 0xFFu;
    return (r << 8) | ((g << 8) << 16) | ((b << 8) << 32) | ((a << 8) << 48);
}

uint32_t gtkColorToArgb(uint64_t gtkColor)
{
    const uint32_t r = static_cast<uint32_t>((gtkColor >> 8) & 0xFFu);
    const uint32_t g = static_cast<uint32_t>((gtkColor >> 24) & 0xFFu);
    const uint32_t b = static_cast<uint32_t>((gtkColor >> 40) & 0xFFu);
    const uint32_t a = static_cast<uint32_t>((gtkColor >> 56) & 0xFFu);
    return (a << 24) | (r << 16) | (g << 8) | b;
}

PickerModelPlan planPickerModelWrite(uint32_t argb, int h, int s, int v, bool updateWas)
{
    PickerModelPlan plan;
    const uint32_t opaque = argb | 0xFF000000u;
    auto add = [&plan](int tag, int32_t value) {
        plan.writes[plan.count].tag = tag;
        plan.writes[plan.count].value = value;
        ++plan.count;
    };
    add(4, h);
    add(5, s);
    add(6, v);
    add(1, static_cast<int32_t>((opaque >> 16) & 0xFFu));
    add(2, static_cast<int32_t>((opaque >> 8) & 0xFFu));
    add(3, static_cast<int32_t>(opaque & 0xFFu));
    if (updateWas) {
        add(7, static_cast<int32_t>(opaque));
    }
    add(8, static_cast<int32_t>(opaque));
    plan.hueActive = (s != 0 && v != 0);
    plan.satActive = (v != 0);
    return plan;
}

PopupKind classifyEntryByVtable(const void* vtable, const void* applyVt, const void* trackVt,
                                const void* eventVt, const void* selectVt)
{
    if (!vtable) return PopupKind::None;
    if (vtable == applyVt) return PopupKind::Apply;
    if (vtable == trackVt) return PopupKind::Track;
    if (vtable == eventVt) return PopupKind::Event;
    if (vtable == selectVt) return PopupKind::Select;
    return PopupKind::None;
}

ApplyPath applyPathOfEntry(PopupKind kind)
{
    switch (kind) {
    case PopupKind::Apply:
        return ApplyPath::ApplyIndex;
    case PopupKind::Track:
    case PopupKind::Event:
        return ApplyPath::SetIndexRaisingMax;
    case PopupKind::Select:
        return ApplyPath::SetIndex;
    case PopupKind::None:
        break;
    }
    return ApplyPath::None;
}

bool shouldRaiseIndexMax(bool wasAppended, int32_t slotIndex, int32_t currentMax)
{
    return wasAppended || slotIndex > currentMax;
}

int32_t raisedIndexMax(int32_t slotIndex, int32_t paletteCount)
{
    return (paletteCount > slotIndex) ? (paletteCount - 1) : slotIndex;
}

bool shouldRaiseMaxOnOpen(int32_t paletteCount, int32_t currentMax)
{
    return paletteCount > 0 && (paletteCount - 1) > currentMax;
}

bool popupPaletteMatchesActive(const void* popupPalette, const void* activePalette)
{
    return !popupPalette || popupPalette == activePalette;
}

bool paletteNamesEqualAscii(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

size_t copyUtf16Truncated(std::u16string_view src, char16_t* dst, size_t cap)
{
    if (!dst || cap == 0) return 0;
    size_t n = std::min<size_t>(src.size(), cap - 1);
    if (n > 0 && n < src.size() && src[n - 1] >= 0xD800u && src[n - 1] <= 0xDBFFu) {
        --n;
    }
    if (n > 0) std::memcpy(dst, src.data(), n * sizeof(char16_t));
    dst[n] = u'\0';
    return n;
}

size_t copyUtf8Truncated(std::string_view src, char* dst, size_t cap)
{
    if (!dst || cap == 0) return 0;
    size_t n = std::min<size_t>(src.size(), cap - 1);
    // src[n] is the first byte left out: a continuation byte there means the cut is inside a code point, so drop it whole.
    if (n < src.size()) {
        while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0u) == 0x80u) --n;
    }
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
    return n;
}

bool slotMatchesExpected(uint32_t currentArgb, std::u16string_view currentName,
                         uint32_t expectedArgb, std::u16string_view expectedName)
{
    return (currentArgb | 0xFF000000u) == (expectedArgb | 0xFF000000u) &&
           currentName == expectedName;
}

int32_t remapIndexAfterDelete(int32_t oldIdx, int32_t deletedSlot)
{
    if (deletedSlot < 0 || oldIdx < 0) return oldIdx;
    if (oldIdx == deletedSlot) return -1;
    if (oldIdx > deletedSlot) return oldIdx - 1;
    return oldIdx;
}

int32_t insertIndexForUndoDelete(int32_t savedSlotIdx, int32_t currentPaletteCount)
{
    if (savedSlotIdx >= 0 && savedSlotIdx <= currentPaletteCount) return savedSlotIdx;
    return -1;
}

bool canRemoveSlotAt(int32_t slotIdx, int32_t currentPaletteCount)
{
    return slotIdx >= 0 && slotIdx < currentPaletteCount;
}

bool canReplaceSlotAt(int32_t slotIdx, int32_t currentPaletteCount)
{
    return slotIdx >= 0 && slotIdx < currentPaletteCount;
}

DipRect intersectRect(const DipRect& a, const DipRect& b)
{
    return DipRect{
        std::max(a.left, b.left),
        std::max(a.top, b.top),
        std::min(a.right, b.right),
        std::min(a.bottom, b.bottom),
    };
}

bool rectContains(const DipRect& r, int32_t x, int32_t y)
{
    return r.left < r.right && r.top < r.bottom &&
           x >= r.left && x < r.right &&
           y >= r.top && y < r.bottom;
}

bool clientPxToDip(int32_t pxX, int32_t pxY, int32_t clientW, int32_t clientH,
                   int32_t winDipW, int32_t winDipH, int32_t& outDipX, int32_t& outDipY)
{
    if (clientW <= 0 || clientH <= 0 || winDipW <= 0 || winDipH <= 0) return false;
    outDipX = static_cast<int32_t>((static_cast<int64_t>(pxX) * winDipW) / clientW);
    outDipY = static_cast<int32_t>((static_cast<int64_t>(pxY) * winDipH) / clientH);
    return true;
}

DipRect computeNodeViewport(int32_t parentOrigX, int32_t parentOrigY,
                            const int32_t frame[4], const int32_t bounds[4],
                            const DipRect& parentClip,
                            int32_t& outChildOrigX, int32_t& outChildOrigY)
{
    const int32_t vpLeft = parentOrigX + frame[0];
    const int32_t vpTop = parentOrigY + frame[1];
    const DipRect vpRect{
        vpLeft,
        vpTop,
        vpLeft + (frame[2] - frame[0]),
        vpTop + (frame[3] - frame[1]),
    };
    outChildOrigX = vpLeft + bounds[0];
    outChildOrigY = vpTop + bounds[1];
    return intersectRect(parentClip, vpRect);
}

void runTeardownOwner(const TeardownEnv& env, const std::string& owner, bool faulted)
{
    if (env.disarmPopupCallbacks) env.disarmPopupCallbacks(owner, faulted);
    if (env.restorePreviews) env.restorePreviews(owner, faulted);
    if (env.detachWatchers) env.detachWatchers(owner, faulted);
    if (env.releasePopupsAndPickers) env.releasePopupsAndPickers(owner, faulted);
}

} // namespace cucu::colorlogic
