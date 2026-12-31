#pragma once
// Pure part of cubays.exp.mixdown: what a request may ask for, the names of the files, how far an export is. No Cubase, no Windows
// calls; exercised by loader/selftest/service_mixdown_selftest.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <cubays/service_mixdown.h>

namespace cucu::service::mixdown {

constexpr int kMaxChannels = 512;
constexpr double kMinRate = 8000, kMaxRate = 384000, kMaxTail = 600;

inline bool optionsOk(const CuMixdownWant& w)
{
    return !(w.flags & ~static_cast<uint32_t>(CU_MIXDOWN_REPLACE)) && !w.reserved && w.channels && w.channelCount >= 1 && w.channelCount <= kMaxChannels &&
           (w.bits == 16 || w.bits == 24 || w.bits == 32) && (w.sampleRate == 0 || (w.sampleRate >= kMinRate && w.sampleRate <= kMaxRate)) &&
           w.tailSeconds >= 0 && w.tailSeconds <= kMaxTail && w.effects >= CU_MIXDOWN_CHANNEL_SETTINGS && w.effects <= CU_MIXDOWN_COMPLETE_MASTER;
}

// Cubase's number of a sample format in its export settings.
inline int32_t depthCode(int32_t bits) { return bits == 16 ? 2 : bits == 24 ? 3 : 5; }

// Cubase goes through the song once for all channels, or once for each where what comes after a channel is in its file.
inline int passesOf(int32_t effects, int channels) { return effects >= CU_MIXDOWN_COMPLETE ? channels : 1; }

// ------------------------------------------------------------------ names
constexpr size_t kMaxName = 120;          // UTF-16 units; the folder needs room in the path too

inline wchar_t lower(wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c; }
inline bool sameName(std::wstring_view a, std::wstring_view b, wchar_t (*fold)(wchar_t) = lower)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](wchar_t x, wchar_t y) { return fold(x) == fold(y); });
}

// "CON", "nul", "com1": Windows takes a device for them, with any extension too.
inline bool deviceName(std::wstring_view name)
{
    std::wstring_view stem = name.substr(0, name.find(L'.'));
    while (!stem.empty() && stem.back() == L' ') stem.remove_suffix(1);
    for (const wchar_t* d : { L"con", L"prn", L"aux", L"nul" }) if (sameName(stem, d)) return true;
    const bool port = stem.size() == 4 && (sameName(stem.substr(0, 3), L"com") || sameName(stem.substr(0, 3), L"lpt"));
    return port && ((stem[3] >= L'1' && stem[3] <= L'9') || stem[3] == 0xB9 || stem[3] == 0xB2 || stem[3] == 0xB3);
}
inline bool badInName(wchar_t c) { return c < 32 || std::wstring_view(L"<>:\"/\\|?*").find(c) != std::wstring_view::npos; }

// A name the client gave: taken as it is or not at all.
inline bool nameOk(std::wstring_view name)
{
    return !name.empty() && name.size() <= kMaxName && std::none_of(name.begin(), name.end(), badInName) && name.front() != L' ' && name.back() != L' ' &&
           name.back() != L'.' && !deviceName(name);
}

// The name of a channel as that of a file.
inline std::wstring fileNameOf(std::wstring name)
{
    for (wchar_t& c : name) if (badInName(c)) c = L'_';
    if (name.size() > kMaxName) name.resize(name[kMaxName - 1] >= 0xD800 && name[kMaxName - 1] < 0xDC00 ? kMaxName - 1 : kMaxName);   // no half of a pair
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    name.erase(0, name.find_first_not_of(L' ') == std::wstring::npos ? name.size() : name.find_first_not_of(L' '));
    if (name.empty()) name = L"Channel";
    return deviceName(name) ? L"_" + name : name;
}

struct Wish { std::wstring given; std::wstring channel; };       // `given` empty: the name of the channel

// The names of the files, without ".wav". False: a given name is none, or is there twice. The names of channels make way: " (2)", " (3)" ..
inline bool namesFor(const std::vector<Wish>& wishes, std::vector<std::wstring>& out, wchar_t (*fold)(wchar_t) = lower)
{
    out.assign(wishes.size(), {});
    const auto taken = [&](std::wstring_view name) {
        return std::any_of(out.begin(), out.end(), [&](const std::wstring& o) { return !o.empty() && sameName(o, name, fold); });
    };
    for (size_t i = 0; i < wishes.size(); ++i) {
        if (wishes[i].given.empty()) continue;
        if (!nameOk(wishes[i].given) || taken(wishes[i].given)) return false;
        out[i] = wishes[i].given;
    }
    for (size_t i = 0; i < wishes.size(); ++i) {
        if (!out[i].empty()) continue;
        const std::wstring name = fileNameOf(wishes[i].channel);
        std::wstring free = name;
        for (int n = 2; taken(free); ++n) free = name + L" (" + std::to_wstring(n) + L")";
        out[i] = std::move(free);
    }
    return true;
}

// ------------------------------------------------------------------ how far it is
// Cubase counts whole seconds of the song, from a start it names (-1: before the first) to `end`, once for each pass.
class Progress {
public:
    void begin(int passes) { passes_ = std::max(1, passes); pass_ = -1; part_ = 0; }
    void start(int32_t from, int32_t end) { ++pass_; from_ = from; end_ = end; }
    void at(int32_t value)
    {
        if (pass_ < 0 || end_ <= from_) return;
        const double here = std::clamp(static_cast<double>(value - from_) / (end_ - from_), 0.0, 1.0);
        part_ = std::max(part_, std::min(1.0, (pass_ + here) / passes_));
    }
    double part() const { return part_; }
private:
    int     passes_ = 1, pass_ = -1;
    int32_t from_ = 0, end_ = 0;
    double  part_ = 0;
};

} // namespace cucu::service::mixdown
