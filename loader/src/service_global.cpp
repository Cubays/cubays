// Core service "cubays.exp.global" v1 (sdk/include/cubays/service_global.h): the table, and reading tempo, time signatures,
// markers, chords and the arranger. Writing: service_global_edit.cpp. The calls into Cubase: service_global_host.cpp. Lists as numbers
// and what a write does to them: service_global_logic.h.
#include <algorithm>
#include <cmath>
#include "service_abi_logic.h"
#include "service_global_internal.h"
#include "service_logic.h"
#include "symbols.h"

namespace cucu::service::global {

namespace {

bool rangeOk(double from, double to) { return std::isfinite(from) && std::isfinite(to) && from >= 0 && to >= from; }
bool inRange(double at, double from, double to) { return at > from - logic::kSame && at < to - logic::kSame; }

int svcTempoInfo(CuGlbTempoInfo* out)
{
    if (!abi::sizeOk(out, sizeof(CuGlbTempoInfo))) return CU_ARR_BAD_ARG;
    return arrange::reading("tempoInfo", [&](const Project& project) -> int {
        const logic::Limits limits = tempoLimits();
        CuGlbTempoInfo t{};
        t.trackOn = !arrange::tempoFixed(project.iface);
        t.fixedBpm = fixedTempo(project.iface);
        t.points = static_cast<int32_t>(eventsOf(listOf(project.iface, What::Tempo), What::Tempo).size());
        t.minBpm = limits.min;
        t.maxBpm = limits.max;
        abi::copyOut(out, t);
        return CU_ARR_OK;
    });
}

int svcTempoList(double fromPpq, double toPpq, CuGlbTempoPoint* out, int cap)
{
    if (cap < 0 || !rangeOk(fromPpq, toPpq)) return CU_ARR_BAD_ARG;
    return arrange::reading("tempoList", [&](const Project& project) -> int {
        int n = 0;
        for (const logic::TempoPoint& p : tempoOf(eventsOf(listOf(project.iface, What::Tempo), What::Tempo))) {
            if (!inRange(p.ppq, fromPpq, toPpq)) continue;
            if (out && n < cap) out[n] = { p.ppq, p.bpm, p.ramp, 0 };
            ++n;
        }
        return n;
    });
}

int svcSignatureList(CuGlbSignature* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("signatureList", [&](const Project& project) -> int {
        CubaseTimeMap map(project.iface);
        const int32_t first = map.firstBar();
        int n = 0;
        for (const logic::Signature& s : signaturesOf(eventsOf(listOf(project.iface, What::Signature), What::Signature))) {
            if (out && n < cap) out[n] = { first + static_cast<int32_t>(s.bar), s.num, s.den, 0, map.barToTicks(s.bar, 0, 0) / arrange::kTicks };
            ++n;
        }
        return n;
    });
}

int svcMarkerList(CuSongMarker* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("markerList", [&](const Project& project) -> int {
        const List list = listOf(project.iface, What::Marker);
        if (!list) return 0;
        CubaseTimeMap map(project.iface);
        int n = 0;
        for (void* object : eventsOf(list, What::Marker)) {
            if (out && n < cap) {
                const arrange::Span span = arrange::spanOf(map, object, list.context.p);
                const bool cycle = isCycleMarker(object);
                CuSongMarker m{ span.start, cycle ? span.end : span.start, markerNumber(object),
                                (cycle ? CU_SONG_MARKER_CYCLE : 0u) | (arrange::isSelected(object) ? CU_SONG_MARKER_SELECTED : 0u), {} };
                abi::copyUtf8Z(m.nameUtf8, sizeof m.nameUtf8, arrange::nameOf(object));
                out[n] = m;
            }
            ++n;
        }
        return n;
    });
}

int svcChordInfo(CuGlbChordInfo* out)
{
    if (!abi::sizeOk(out, sizeof(CuGlbChordInfo))) return CU_ARR_BAD_ARG;
    return arrange::reading("chordInfo", [&](const Project& project) -> int {
        CuGlbChordInfo c{};
        if (const List list = listOf(project.iface, What::Chord)) {
            const ChordFlags flags = chordFlags(list);
            c.exists = 1;
            c.chords = static_cast<int32_t>(eventsOf(list, What::Chord).size());
            c.scales = scaleCount(list);
            c.autoScales = flags.autoScales;
            c.autoVoicings = flags.autoVoicings;
            for (void* track : arrange::allTracks(project.iface)) c.followers += followOf(track) > 0;
        }
        abi::copyOut(out, c);
        return CU_ARR_OK;
    });
}

int svcChordList(double fromPpq, double toPpq, CuGlbChord* out, int cap)
{
    if (cap < 0 || !rangeOk(fromPpq, toPpq) || (out && cap && !abi::sizeOk(out, sizeof(CuGlbChord)))) return CU_ARR_BAD_ARG;
    return arrange::reading("chordList", [&](const Project& project) -> int {
        const List list = listOf(project.iface, What::Chord);
        if (!list) return 0;
        CubaseTimeMap map(project.iface);
        int n = 0;
        for (void* object : eventsOf(list, What::Chord)) {
            const ChordRead c = chordOf(map, list, object);
            if (!inRange(c.chord.ppq, fromPpq, toPpq)) continue;
            if (out && n < cap) {
                CuGlbChord o{ sizeof(CuGlbChord), c.chord.root, c.chord.bass, c.chord.notes, c.chord.ppq, {} };
                abi::copyUtf8Z(o.nameUtf8, sizeof o.nameUtf8, c.name);
                out[n] = o;
            }
            ++n;
        }
        return n;
    });
}

int svcChordParse(const char* text, CuGlbChord* out)
{
    logic::Chord c;
    if (!text || !abi::sizeOk(out, sizeof(CuGlbChord)) || !logic::parseChord(text, c)) return CU_ARR_BAD_ARG;
    abi::copyOut(out, CuGlbChord{ sizeof(CuGlbChord), c.root, c.bass, c.notes, 0, {} });
    return CU_ARR_OK;
}

int svcFollows(CuTrack track)
{
    return arrange::reading("follows", [&](const Project&) -> int {
        arrange::TrackRef t;
        if (Verdict v = arrange::findTrack(track, t); !v.ok()) return v.status;
        const int mode = followOf(t.object);
        return mode < 0 ? CU_ARR_WRONG_KIND : mode;
    });
}

// ------------------------------------------------------------------ arranger
std::vector<logic::Section> sectionsOf(CubaseTimeMap& map, const List& list, const std::vector<void*>& objects)
{
    std::vector<logic::Section> all;
    for (void* object : objects) {
        const arrange::Span span = arrange::spanOf(map, object, list.context.p);
        all.push_back({ span.start, span.end, arrange::nameOf(object) });
    }
    return all;
}

int svcSectionList(CuGlbSection* out, int cap)
{
    if (cap < 0 || (out && cap && !abi::sizeOk(out, sizeof(CuGlbSection)))) return CU_ARR_BAD_ARG;
    return arrange::reading("sectionList", [&](const Project& project) -> int {
        const List list = listOf(project.iface, What::Arranger);
        if (!list) return 0;
        CubaseTimeMap map(project.iface);
        const std::vector<logic::Section> all = sectionsOf(map, list, eventsOf(list, What::Arranger));
        std::vector<std::string> names;
        for (const logic::Section& s : all) names.push_back(s.name);
        const std::vector<logic::Nth> nth = logic::nthOfName(names);
        for (size_t i = 0; out && i < all.size() && i < static_cast<size_t>(cap); ++i) {
            CuGlbSection o{ sizeof(CuGlbSection), nth[i].nth, nth[i].of, 0, all[i].start, all[i].end, {} };
            abi::copyUtf8Z(o.nameUtf8, sizeof o.nameUtf8, all[i].name);
            out[i] = o;
        }
        return static_cast<int>(all.size());
    });
}

// What the chains play, every section by its index.
std::vector<Chain> chainsWithSections(const List& list, const std::vector<void*>& sections)
{
    std::vector<Chain> all = chainsOf(list);
    for (Chain& c : all)
        for (auto& [object, entry] : c.entries) {
            const auto it = std::find(sections.begin(), sections.end(), object);
            entry.section = it == sections.end() ? -1 : static_cast<int>(it - sections.begin());
        }
    return all;
}
std::vector<CuGlbChainStep> stepsOf(const Chain& chain, const std::vector<logic::Section>& sections)
{
    std::vector<logic::Entry> entries;
    for (const auto& e : chain.entries) entries.push_back(e.second);
    return logic::stepsOf(entries, sections);
}

int svcChainList(CuGlbChain* out, int cap)
{
    if (cap < 0 || (out && cap && !abi::sizeOk(out, sizeof(CuGlbChain)))) return CU_ARR_BAD_ARG;
    return arrange::reading("chainList", [&](const Project& project) -> int {
        const List list = listOf(project.iface, What::Arranger);
        if (!list) return 0;
        CubaseTimeMap map(project.iface);
        const std::vector<void*> objects = eventsOf(list, What::Arranger);
        const std::vector<logic::Section> sections = sectionsOf(map, list, objects);
        const std::vector<Chain> all = chainsWithSections(list, objects);
        for (size_t i = 0; out && i < all.size() && i < static_cast<size_t>(cap); ++i) {
            CuGlbChain o{ sizeof(CuGlbChain), all[i].active, static_cast<int32_t>(stepsOf(all[i], sections).size()), 0, {} };
            abi::copyUtf8Z(o.nameUtf8, sizeof o.nameUtf8, all[i].name);
            out[i] = o;
        }
        return static_cast<int>(all.size());
    });
}

int svcChainSteps(int32_t chain, CuGlbChainStep* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("chainSteps", [&](const Project& project) -> int {
        const List list = listOf(project.iface, What::Arranger);
        const std::vector<void*> objects = eventsOf(list, What::Arranger);
        const std::vector<Chain> all = list ? chainsWithSections(list, objects) : std::vector<Chain>();
        if (chain < 0 || static_cast<size_t>(chain) >= all.size()) return CU_ARR_GONE;
        CubaseTimeMap map(project.iface);
        const std::vector<CuGlbChainStep> steps = stepsOf(all[static_cast<size_t>(chain)], sectionsOf(map, list, objects));
        if (out) std::copy_n(steps.begin(), std::min(steps.size(), static_cast<size_t>(cap)), out);
        return static_cast<int>(steps.size());
    });
}

int svcArrangerMode()
{
    return arrange::reading("arrangerMode", [&](const Project& project) -> int {
        const List list = listOf(project.iface, What::Arranger);
        return list && arrangerMode(list) > 0;
    });
}

const CuGlobalApi kApi = {
    CU_GLOBAL_API_VERSION, sizeof(CuGlobalApi), 0, 0,
    svcTempoInfo, svcTempoList, editTempoReplace, editSetTempoTrack,
    svcSignatureList, editSignatureSet, editSignatureRemove,
    editMarkerAdd, editMarkerChange, editMarkerDelete,
    svcChordInfo, svcChordList, editChordsReplace, svcChordParse, svcFollows,
    svcSectionList, editSectionAdd, editSectionChange, editSectionDelete, svcChainList, svcChainSteps,
    svcArrangerMode, editSetArrangerMode, svcMarkerList,
};

const void* initGlobal(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map not trusted"; return nullptr; }
    return arrange::resolveHost(why) && resolveHost(why) ? &kApi : nullptr;
}

} // namespace
} // namespace cucu::service::global

namespace cucu::service {

extern const Desc kGlobalService = {
    CU_SVC_GLOBAL_NAME, CU_GLOBAL_API_VERSION, true, global::initGlobal, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
