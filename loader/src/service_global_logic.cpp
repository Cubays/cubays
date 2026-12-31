#include "service_global_logic.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <type_traits>

namespace cucu::service::global::logic {
namespace {

bool near(double a, double b) { return std::fabs(a - b) <= kSame; }

// What is asked for a range, before its points are looked at. `count`: of the points.
Verdict checkRange(const Range& r, size_t count, After after, int most)
{
    if (!std::isfinite(r.from) || !std::isfinite(r.to)) return refuse(CU_ARR_BAD_ARG, -1, "a border of the range is not a number");
    if (count > static_cast<size_t>(most)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d of them", most);
    if (r.from < 0 || r.from > r.end + kSame || r.to < r.from) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the range is reversed, or it does not begin inside the project");
    if (r.to <= r.from + kSame && after == After::Keep) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the range is empty: nothing in it can change and be as before behind it");
    return {};
}

// Whether the position fits: rising, in the range. `atEnd`: it may be the end of the range itself.
template <class T> Verdict checkPlace(const std::vector<T>& all, size_t i, const Range& r, bool atEnd)
{
    const int item = static_cast<int>(i);
    const double at = all[i].ppq;
    if (!std::isfinite(at)) return refuse(CU_ARR_BAD_ARG, item, "its position is not a number");
    if (i && at < all[i - 1].ppq + kSame) return refuse(CU_ARR_BAD_ARG, item, "the positions do not rise");
    if (at < r.from - kSame || at > r.to + kSame || (!atEnd && at > r.to - kSame)) return refuse(CU_ARR_OUT_OF_RANGE, item, "it is not in the range");
    if (at > r.end + kSame) return refuse(CU_ARR_OUT_OF_RANGE, item, "it is behind the end of the project");
    return {};
}

template <class T> Changes compare(const std::vector<T>& old, const std::vector<T>& now, bool fixedFirst)
{
    Changes c;
    size_t i = 0, k = 0;
    if (fixedFirst && !old.empty() && !now.empty()) {
        c.first = !same(old[0], now[0]);
        i = k = 1;
    }
    const auto place = [](const T& x) { if constexpr (std::is_same_v<T, Signature>) return static_cast<double>(x.bar); else return x.ppq; };
    while (i < old.size() || k < now.size()) {
        if (i < old.size() && k < now.size() && same(old[i], now[k])) { ++i; ++k; }
        else if (k >= now.size() || (i < old.size() && place(old[i]) <= place(now[k]) + kSame)) c.remove.push_back(i++);
        else c.insert.push_back(k++);
    }
    return c;
}

} // namespace

std::optional<After> afterOf(int after)
{
    switch (after) {
    case CU_GLB_AFTER_KEEP: return After::Keep;
    case CU_GLB_AFTER_HOLD: return After::Hold;
    case CU_GLB_AFTER_RAW:  return After::Raw;
    }
    return std::nullopt;
}

// ------------------------------------------------------------------ tempo
bool sameBpm(double a, double b) { return std::fabs(a - b) <= 1e-6 * std::max(std::fabs(a), std::fabs(b)) + 1e-9; }

double tempoAt(const Tempo& all, double ppq)
{
    if (all.empty()) return 120;
    size_t i = 0;
    while (i + 1 < all.size() && all[i + 1].ppq <= ppq + kSame) ++i;
    const TempoPoint& a = all[i];
    if (i + 1 == all.size() || !all[i + 1].ramp || ppq <= a.ppq) return a.bpm;
    const TempoPoint& b = all[i + 1];
    return a.bpm + (b.bpm - a.bpm) * (ppq - a.ppq) / (b.ppq - a.ppq);
}

Verdict writeTempo(const Tempo& old, const Range& r, const std::vector<TempoPoint>& points, After after, const Limits& limits, Tempo& out)
{
    out = old;
    if (old.empty()) return refuse(CU_ARR_FAILED, -1, "the project has no tempo at its start");
    if (Verdict v = checkRange(r, points.size(), after, CU_GLB_POINTS_MAX); !v.ok()) return v;
    const bool toEnd = r.to >= r.end - kSame;                     // nothing behind it that could be kept
    std::vector<TempoPoint> mine = points;
    for (size_t i = 0; i < mine.size(); ++i) {
        if (Verdict v = checkPlace(mine, i, r, true); !v.ok()) return v;
        if (!(mine[i].bpm >= limits.min && mine[i].bpm <= limits.max))
            return refuse(CU_ARR_OUT_OF_RANGE, static_cast<int>(i), "Cubase takes a tempo from %g to %g", limits.min, limits.max);
    }

    const auto inRange = [&](double at) { return at > r.from - kSame && at < r.to - kSame; };
    Tempo left, right;
    bool any = false;
    for (const TempoPoint& p : old) (p.ppq < r.from - kSame ? left : right).push_back(p);
    const std::optional<TempoPoint> next = right.empty() ? std::nullopt : std::optional<TempoPoint>(right.front());   // where the tempo went from the left
    right.erase(std::remove_if(right.begin(), right.end(), [&](const TempoPoint& p) { any |= inRange(p.ppq); return inRange(p.ppq); }), right.end());
    const bool endPoint = !mine.empty() && near(mine.back().ppq, r.to) && r.to > r.from + kSame;   // yours at the end of the range
    if (mine.empty() && !any) return {};
    if (after != After::Keep && !mine.empty() && !right.empty() && near(right.front().ppq, mine.back().ppq)) right.erase(right.begin());

    if (after == After::Raw) {
        if (left.empty() && (mine.empty() || mine.front().ppq > kSame)) left.push_back({ 0, old.front().bpm, false });
        out = left;
        out.insert(out.end(), mine.begin(), mine.end());
        out.insert(out.end(), right.begin(), right.end());
        out.front().ppq = old.front().ppq;
        out.front().ramp = old.front().ramp;
        return {};
    }

    // ---- the border on the left
    if (left.empty()) {
        if (mine.empty() || !near(mine.front().ppq, 0)) left.push_back(old.front());               // it stays where it is
        else { left.push_back({ old.front().ppq, mine.front().bpm, old.front().ramp }); mine.erase(mine.begin()); }
    } else {
        const bool mineThere = !mine.empty() && near(mine.front().ppq, r.from);
        if (next && next->ramp) {
            // A ramp comes in from the left. It ends at the border on the value it had there, or a tick before yours.
            if (!mineThere) left.push_back({ r.from, tempoAt(old, r.from), true });
            else if (sameBpm(mine.front().bpm, tempoAt(old, r.from))) mine.front().ramp = true;
            else {
                const double at = r.from - kTick;
                if (at > left.back().ppq + kSame) left.push_back({ at, tempoAt(old, at), true });
                mine.front().ramp = false;
            }
        } else if (mineThere) mine.front().ramp = false;
        else if (!mine.empty() && mine.front().ramp) left.push_back({ r.from, left.back().bpm, false });   // yours begins here, not further left
    }
    out = left;
    out.insert(out.end(), mine.begin(), mine.end());

    // ---- the border on the right
    if (after == After::Hold) {
        if (!right.empty()) right.front().ramp = false;
    } else if (!toEnd) {
        const double was = tempoAt(old, r.to);
        const bool there = !right.empty() && near(right.front().ppq, r.to);
        if (endPoint) {
            TempoPoint& last = out.back();
            const auto no = [&](const char* why) { out = old; return refuse(CU_ARR_BAD_ARG, static_cast<int>(points.size()) - 1, "%s", why); };
            if (!last.ramp) return no("it is at the end of the range, where the tempo is to be as before: only a ramp can end there");
            if (sameBpm(last.bpm, was)) {
                if (there) right.erase(right.begin());            // your ramp arrives at the old tempo
                last.ppq = r.to;
            } else {
                last.ppq = r.to - kTick;
                if (out.size() > 1 && out[out.size() - 2].ppq > last.ppq - kSame) return no("the ramp is shorter than a tick");
                right.insert(right.begin(), { r.to, was, false });
                if (there) right.erase(right.begin() + 1);
            }
        } else if (there) {
            right.front().ramp = false;
        } else if (!sameBpm(out.back().bpm, was) || (!right.empty() && right.front().ramp)) {
            right.insert(right.begin(), { r.to, was, false });
        }
    }
    out.insert(out.end(), right.begin(), right.end());
    return {};
}

bool same(const TempoPoint& a, const TempoPoint& b) { return near(a.ppq, b.ppq) && sameBpm(a.bpm, b.bpm) && a.ramp == b.ramp; }

// ------------------------------------------------------------------ time signature
Signature signatureAt(const Signatures& all, int64_t bar)
{
    Signature s;
    for (const Signature& x : all) if (x.bar <= bar) s = x;
    return s;
}

Verdict writeSignature(const Signatures& old, int64_t bar, int64_t bars, int num, int den, Signatures& out)
{
    out = old;
    if (old.empty()) return refuse(CU_ARR_FAILED, -1, "the project has no time signature at its start");
    if (bar < 0) return refuse(CU_ARR_OUT_OF_RANGE, -1, "this bar is before the start of the project");
    if (bars < 0) return refuse(CU_ARR_BAD_ARG, -1, "a number of bars is not below 0");
    if (num < 1 || num > 32 || den < 1 || den > 32 || (den & (den - 1))) return refuse(CU_ARR_OUT_OF_RANGE, -1, "a time signature is 1 to 32 over 1, 2, 4, 8, 16 or 32");
    Signatures now;
    const Signature wanted{ bar, num, den }, back = signatureAt(old, bar + bars);
    const auto add = [&](Signature s) {                          // one that says what holds already is left out
        if (now.empty() || now.back().num != s.num || now.back().den != s.den) now.push_back(s);
    };
    for (const Signature& s : old) if (s.bar < bar) now.push_back(s);
    add(wanted);
    if (bars) add({ bar + bars, back.num, back.den });
    for (const Signature& s : old)
        if (s.bar > bar && s.bar > bar + bars) now.push_back(s);
    out = std::move(now);
    return {};
}

bool same(const Signature& a, const Signature& b) { return a.bar == b.bar && a.num == b.num && a.den == b.den; }

// ------------------------------------------------------------------ chords
bool same(const Chord& a, const Chord& b)
{
    return near(a.ppq, b.ppq) && a.notes == b.notes && (!a.notes || (a.root == b.root && a.bass == b.bass));
}

Verdict writeChords(const Chords& old, const Range& r, const Chords& chords, After after, Chords& out)
{
    out = old;
    if (Verdict v = checkRange(r, chords.size(), after, CU_GLB_POINTS_MAX); !v.ok()) return v;
    const bool atOnce = r.to <= r.from + kSame;                 // one chord there, up to the next
    for (size_t i = 0; i < chords.size(); ++i) {
        const Chord& c = chords[i];
        if (Verdict v = checkPlace(chords, i, r, atOnce); !v.ok()) return v;
        if (c.root < 0 || c.root > 11 || c.bass < 0 || c.bass > 11) return refuse(CU_ARR_OUT_OF_RANGE, static_cast<int>(i), "root and bass are from 0 (C) to 11 (B)");
        if (c.notes & ~kAllNotes) return refuse(CU_ARR_OUT_OF_RANGE, static_cast<int>(i), "the notes of a chord are 1 to 11 semitones above its root");
    }
    Chords now;
    const Chord* held = nullptr;                                 // at the end of the range, before the write
    bool begins = false, any = false;                            // one begins there; there were some in the range
    const auto inRange = [&](double at) { return at > r.from - kSame && (at < r.to - kSame || (atOnce && !chords.empty() && near(at, r.from))); };
    for (const Chord& c : old) {
        if (c.ppq < r.to + kSame) held = &c;
        begins |= near(c.ppq, r.to);
        any |= inRange(c.ppq);
        if (c.ppq < r.from - kSame) now.push_back(c);
    }
    if (chords.empty() && !any) return {};
    now.insert(now.end(), chords.begin(), chords.end());
    if (after == After::Keep && !begins && held && r.to < r.end - kSame) {
        Chord back = *held;
        back.ppq = r.to;
        Chord last = now.empty() ? Chord{} : now.back();
        last.ppq = r.to;
        if (now.empty() || !same(last, back)) now.push_back(back);
    }
    for (const Chord& c : old) if (c.ppq > r.from - kSame && !inRange(c.ppq)) now.push_back(c);
    out = std::move(now);
    return {};
}

namespace {

// A letter with its sharps and flats, as a pitch class; takes it off the text.
std::optional<int> takeNote(std::string_view& t)
{
    static constexpr int kPitch[7] = { 9, 11, 0, 2, 4, 5, 7 };
    if (t.empty() || t[0] < 'A' || t[0] > 'G') return std::nullopt;
    int pitch = kPitch[t[0] - 'A'];
    t.remove_prefix(1);
    for (;;) {
        const auto take = [&](std::string_view s) { if (t.substr(0, s.size()) != s) return false; t.remove_prefix(s.size()); return true; };
        if (take("#") || take("\xE2\x99\xAF")) ++pitch;
        else if (take("b") || take("\xE2\x99\xAD")) --pitch;
        else return (pitch + 24) % 12;
    }
}

constexpr uint32_t bit(int semitones) { return 1u << ((semitones + 11) % 12); }      // 1..11 above the root

struct Parts {
    uint32_t third = bit(4), fifth = bit(7), more = 0;
    bool major = false;                    // a major 7, wherever a 7 is meant
    void seventh() { more |= bit(major ? 11 : 10); }
};
struct Word { const char* text; void (*apply)(Parts&); };
// The longer one before the one it begins with.
constexpr Word kWords[] = {
    { "maj13", [](Parts& p) { p.major = true; p.seventh(); p.more |= bit(2) | bit(9); } },
    { "maj11", [](Parts& p) { p.major = true; p.seventh(); p.more |= bit(2) | bit(5); } },
    { "maj9",  [](Parts& p) { p.major = true; p.seventh(); p.more |= bit(2); } },
    { "maj7",  [](Parts& p) { p.major = true; p.seventh(); } },
    { "maj",   [](Parts& p) { p.major = true; } },
    { "min",   [](Parts& p) { p.third = bit(3); } },
    { "dim7",  [](Parts& p) { p.third = bit(3); p.fifth = bit(6); p.more |= bit(9); } },
    { "dim",   [](Parts& p) { p.third = bit(3); p.fifth = bit(6); } },
    { "hdim7", [](Parts& p) { p.third = bit(3); p.fifth = bit(6); p.more |= bit(10); } },
    { "aug",   [](Parts& p) { p.fifth = bit(8); } },
    { "sus24", [](Parts& p) { p.third = bit(2) | bit(5); } },
    { "sus2",  [](Parts& p) { p.third = bit(2); } },
    { "sus4",  [](Parts& p) { p.third = bit(5); } },
    { "sus",   [](Parts& p) { p.third = bit(5); } },
    { "add2",  [](Parts& p) { p.more |= bit(2); } },
    { "add4",  [](Parts& p) { p.more |= bit(5); } },
    { "add6",  [](Parts& p) { p.more |= bit(9); } },
    { "add9",  [](Parts& p) { p.more |= bit(2); } },
    { "add11", [](Parts& p) { p.more |= bit(5); } },
    { "add13", [](Parts& p) { p.more |= bit(9); } },
    { "add",   [](Parts&) {} },                      // add#11: the note follows
    { "no3",   [](Parts& p) { p.third = 0; } },
    { "no5",   [](Parts& p) { p.fifth = 0; } },
    { "omit3", [](Parts& p) { p.third = 0; } },
    { "omit5", [](Parts& p) { p.fifth = 0; } },
    { "b5",    [](Parts& p) { p.fifth = bit(6); } },
    { "#5",    [](Parts& p) { p.fifth = bit(8); } },
    { "b9",    [](Parts& p) { p.more |= bit(1); } },
    { "#9",    [](Parts& p) { p.more |= bit(3); } },
    { "#11",   [](Parts& p) { p.more |= bit(6); } },
    { "b13",   [](Parts& p) { p.more |= bit(8); } },
    { "6/9",   [](Parts& p) { p.more |= bit(9) | bit(2); } },
    { "69",    [](Parts& p) { p.more |= bit(9) | bit(2); } },
    { "13",    [](Parts& p) { p.seventh(); p.more |= bit(2) | bit(9); } },
    { "11",    [](Parts& p) { p.seventh(); p.more |= bit(2) | bit(5); } },
    { "9",     [](Parts& p) { p.seventh(); p.more |= bit(2); } },
    { "7",     [](Parts& p) { p.seventh(); } },
    { "6",     [](Parts& p) { p.more |= bit(9); } },
    { "5",     [](Parts& p) { p.third = 0; } },
    { "m",     [](Parts& p) { p.third = bit(3); } },
    { "+",     [](Parts& p) { p.fifth = bit(8); } },
    { "\xC2\xB0" "7", [](Parts& p) { p.third = bit(3); p.fifth = bit(6); p.more |= bit(9); } },
    { "\xC2\xB0", [](Parts& p) { p.third = bit(3); p.fifth = bit(6); } },
    { "\xC3\xB8" "7", [](Parts& p) { p.third = bit(3); p.fifth = bit(6); p.more |= bit(10); } },
    { "\xC3\xB8", [](Parts& p) { p.third = bit(3); p.fifth = bit(6); p.more |= bit(10); } },
};

void replaceAll(std::string& s, std::string_view from, std::string_view to)
{
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
}

} // namespace

bool parseChord(std::string_view text, Chord& out)
{
    std::string clean;
    for (const char c : text)
        if (c != ' ' && c != '(' && c != ')' && c != ',') clean += c;
    if (clean == "N.C." || clean == "NC" || clean == "N.C") { out = { out.ppq }; return true; }
    std::string_view t = clean;
    const std::optional<int> root = takeNote(t);
    if (!root) return false;
    int bass = *root;
    if (const size_t slash = t.rfind('/'); slash != std::string_view::npos && slash + 1 < t.size() && t[slash + 1] >= 'A') {
        std::string_view low = t.substr(slash + 1);
        const std::optional<int> note = takeNote(low);
        if (!note || !low.empty()) return false;
        bass = *note;
        t = t.substr(0, slash);
    }
    // the other ways to write the same
    std::string rest(t);
    if (!rest.empty() && rest[0] == '-') rest[0] = 'm';
    replaceAll(rest, "\xE2\x99\xAF", "#");
    replaceAll(rest, "\xE2\x99\xAD", "b");
    replaceAll(rest, "\xCE\x94", "maj");                         // the Greek delta
    replaceAll(rest, "\xE2\x88\x86", "maj");                     // the sign that looks like it
    replaceAll(rest, "Maj", "maj");
    replaceAll(rest, "M", "maj");
    replaceAll(rest, "-5", "b5");
    replaceAll(rest, "-9", "b9");
    replaceAll(rest, "+5", "#5");
    replaceAll(rest, "+9", "#9");
    replaceAll(rest, "+11", "#11");
    if (rest == "maj") rest.clear();
    else if (rest == "\xC2\xB0" || rest == "o") rest = "dim";
    else if (rest == "o7") rest = "dim7";
    Parts p;
    t = rest;
    while (!t.empty()) {
        const auto* word = std::find_if(std::begin(kWords), std::end(kWords), [&](const Word& w) { return t.substr(0, std::char_traits<char>::length(w.text)) == w.text; });
        if (word == std::end(kWords)) return false;
        word->apply(p);
        t.remove_prefix(std::char_traits<char>::length(word->text));
    }
    out = { out.ppq, *root, bass, p.third | p.fifth | p.more };
    return true;
}

// ------------------------------------------------------------------ from one list to the other
Changes changesOf(const Tempo& old, const Tempo& now) { return compare(old, now, true); }
Changes changesOf(const Signatures& old, const Signatures& now) { return compare(old, now, true); }
Changes changesOf(const Chords& old, const Chords& now) { return compare(old, now, false); }

// ------------------------------------------------------------------ arranger
std::vector<Nth> nthOfName(const std::vector<std::string>& names)
{
    std::map<std::string, int> count;
    std::vector<Nth> all;
    for (const std::string& n : names) all.push_back({ ++count[n], 0 });
    for (size_t i = 0; i < names.size(); ++i) all[i].of = count[names[i]];
    return all;
}

std::vector<CuGlbChainStep> stepsOf(const std::vector<Entry>& entries, const std::vector<Section>& sections)
{
    std::vector<CuGlbChainStep> steps;
    std::vector<std::string> names;
    for (size_t i = 0; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        if (e.section < 0 || static_cast<size_t>(e.section) >= sections.size()) continue;
        const Section& s = sections[static_cast<size_t>(e.section)];
        const int whole = std::clamp(e.times, 0, 100000), passes = whole + (e.part > 0 ? 1 : 0);
        for (int k = 1; k <= passes; ++k) {
            CuGlbChainStep step{};
            step.section = e.section;
            step.entry = static_cast<int32_t>(i);
            step.pass = k;
            step.passes = passes;
            step.startPpq = s.start;
            step.endPpq = k > whole ? s.start + (s.end - s.start) * e.part : s.end;
            steps.push_back(step);
            names.push_back(s.name);
        }
    }
    const std::vector<Nth> nth = nthOfName(names);
    for (size_t i = 0; i < steps.size(); ++i) {
        steps[i].nth = nth[i].nth;
        steps[i].ofName = nth[i].of;
    }
    return steps;
}

} // namespace cucu::service::global::logic
