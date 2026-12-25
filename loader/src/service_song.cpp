// Core service "cubays.exp.song" v1 (sdk/include/cubays/service_song.h): the table, transport, tempo and time signature.
#include <windows.h>
#include <cstddef>
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_global_internal.h"
#include "service_logic.h"
#include "service_mixer_internal.h"
#include "service_song_internal.h"
#include "service_song_logic.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::song {

using arrange::guarded;
using arrange::Project;

Outcome projectFor(const std::string& mod, Project& out)
{
    const arrange::Verdict v = arrange::findProject(mod, out);
    return v.ok() ? Outcome{} : Outcome{ v.status == CU_ARR_NO_PROJECT ? CU_SONG_NO_PROJECT : CU_SONG_BUSY, v.text };
}

Outcome checkCalm()
{
    if (arrange::recording()) return { CU_SONG_RECORDING, "Cubase is recording" };
    if (undo::inProgress()) return { CU_SONG_BUSY, "Cubase is undoing or redoing" };
    if (dialogOpen() != 0) return { CU_SONG_BUSY, "a dialog is open in Cubase" };
    return {};
}

double secondsAt(void* project, double ppq) { return arrange::CubaseTimeMap(project).toSeconds(ppq * arrange::kTicks); }

namespace {

double ppqAt(arrange::TimeMap& map, double seconds) { return arrange::snapTicks(map.toTicks(seconds)) / arrange::kTicks; }

int faulted(const char* what)
{
    CU_LOGE("cubays.exp.song: Cubase faulted in %s", what);
    return CU_SONG_FAULT;
}

// A function that only reads: what `f(project)` answers, or why it cannot be asked.
template <class F> int reading(const char* what, F&& f)
{
    if (!onUiThread()) return CU_SONG_BAD_ARG;
    int answer = CU_SONG_FAULT;
    const bool ok = guarded([&] {
        Project project;
        const Outcome o = projectFor(currentOwner(), project);
        answer = o.ok() ? static_cast<int>(f(project)) : o.status;
    });
    return ok ? answer : faulted(what);
}

// A function that changes something: `look(project)` reads and answers CU_SONG_OK to go on (positive: there is nothing to
// change), then `change(project)` runs without a guard of ours (runtime.h, callMod).
template <class Look, class Change> int changing(const CuHost* self, std::string& mod, const char* what, Look&& look, Change&& change)
{
    if (!onUiThread() || !self || !liveHostId(self, mod)) return CU_SONG_BAD_ARG;
    if (working()) return CU_SONG_BUSY;
    Project project;
    int answer = CU_SONG_FAULT;
    const bool ok = guarded([&] {
        const Outcome o = projectFor(mod, project);
        answer = o.ok() ? static_cast<int>(look(project)) : o.status;
    });
    if (!ok) return faulted(what);
    return answer == CU_SONG_OK ? static_cast<int>(change(project)) : answer > 0 ? static_cast<int>(CU_SONG_OK) : answer;
}
constexpr int kNothingToDo = 1;

// ------------------------------------------------------------------ transport
int svcTransport(CuSongTransport* out)
{
    if (!abi::sizeOk(out, sizeof(CuSongTransport))) return CU_SONG_BAD_ARG;
    return reading("transport", [&](const Project& project) -> int {
        const Transport transport;
        if (!transport) return CU_SONG_FAILED;
        arrange::CubaseTimeMap map(project.iface);
        CuSongTransport t{};
        t.flags = (transport.playing() ? CU_SONG_PLAYING : 0) | (arrange::recording() ? CU_SONG_RECORDING_ON : 0) |
                  (transport.cycle() ? CU_SONG_CYCLE : 0);
        t.positionSeconds = transport.position();
        t.positionPpq = ppqAt(map, t.positionSeconds);
        t.leftPpq = ppqAt(map, transport.left());
        t.rightPpq = ppqAt(map, transport.right());
        abi::copyOut(out, t);
        return CU_SONG_OK;
    });
}

// `look(project)` as in changing; `move(transport, project)`.
template <class Look, class Move> int moving(const CuHost* self, const char* what, Look&& look, Move&& move)
{
    std::string mod;
    return changing(self, mod, what, [&](const Project& project) -> int {
        return arrange::recording() ? static_cast<int>(CU_SONG_RECORDING) : static_cast<int>(look(project));
    }, [&](const Project& project) -> int {
        const Transport transport;
        return transport ? static_cast<int>(move(transport, project)) : static_cast<int>(CU_SONG_FAILED);
    });
}
int always(const Project&) { return CU_SONG_OK; }

int svcPlay(const CuHost* self)
{
    return moving(self, "play", always, [](const Transport& t, const Project&) {
        if (!t.playing()) t.play();
        return CU_SONG_OK;
    });
}
int svcStop(const CuHost* self)
{
    return moving(self, "stop", always, [](const Transport& t, const Project&) {
        if (t.playing()) t.stop();          // Cubase takes a stop while it stands still for a wish to move the cursor
        return CU_SONG_OK;
    });
}
int svcLocate(const CuHost* self, double ppq)
{
    return moving(self, "locate", [&](const Project& project) {
        return ppq >= 0 && ppq <= arrange::projectEndPpq(project.iface) ? CU_SONG_OK : CU_SONG_OUT_OF_RANGE;
    }, [&](const Transport& t, const Project& project) {
        t.locate(secondsAt(project.iface, ppq));
        return CU_SONG_OK;
    });
}
int svcSetLocators(const CuHost* self, double leftPpq, double rightPpq)
{
    return moving(self, "setLocators", [&](const Project& project) {
        return locatorsOk(leftPpq, rightPpq, arrange::projectEndPpq(project.iface)) ? CU_SONG_OK : CU_SONG_OUT_OF_RANGE;
    }, [&](const Transport& t, const Project& project) {
        t.setLocators(secondsAt(project.iface, leftPpq), secondsAt(project.iface, rightPpq));
        return CU_SONG_OK;
    });
}
int svcSetCycle(const CuHost* self, int on)
{
    return moving(self, "setCycle", always, [&](const Transport& t, const Project&) {
        if (t.cycle() != (on != 0)) t.setCycle(on != 0);
        return t.cycle() == (on != 0) ? CU_SONG_OK : CU_SONG_FAILED;
    });
}

// ------------------------------------------------------------------ tempo and time signature
using TempoList = global::logic::Tempo;
using SignatureList = global::logic::Signatures;
Writing g_writing;                       // nothing of global:: that writes or reads a value is called without it
// The answer when tempo and time signature cannot be written on this Cubase.
int checkWriting(const std::string& mod)
{
    if (!g_writing.missing.empty()) CU_LOGW("[%s] cubays.exp.song: not written: %s", mod.c_str(), g_writing.missing.c_str());
    return g_writing.status();
}
TempoList tempoEvents(void* project) { return global::tempoOf(global::eventsOf(global::listOf(project, global::What::Tempo), global::What::Tempo)); }
SignatureList signatureEvents(void* project)
{
    return global::signaturesOf(global::eventsOf(global::listOf(project, global::What::Signature), global::What::Signature));
}

// How many tempo events or time signatures there are, and where the second one is.
struct Changes { int32_t count = 0; double nextPpq = -1; };
Changes changesOn(const Project& project, arrange::CubaseTimeMap& map, global::What what)
{
    const global::List list = global::listOf(project.iface, what);
    const std::vector<void*> events = global::eventsOf(list, what);
    return { static_cast<int32_t>(events.size()), events.size() > 1 ? arrange::spanOf(map, events[1], list.context.p).start : -1 };
}

int svcTempo(CuSongTempo* out)
{
    if (!abi::sizeOk(out, offsetof(CuSongTempo, nextTempoPpq))) return CU_SONG_BAD_ARG;
    return reading("tempo", [&](const Project& project) {
        arrange::CubaseTimeMap map(project.iface);
        const arrange::SigPosition start = map.sigAt(0);
        CuSongTempo t{};
        t.flags = arrange::tempoFixed(project.iface) ? CU_SONG_TEMPO_FIXED : 0;
        t.bpm = map.bpmAt(0);
        t.sigNumerator = start.num;
        t.sigDenominator = start.den;
        const Changes tempi = changesOn(project, map, global::What::Tempo), signatures = changesOn(project, map, global::What::Signature);
        t.tempoEvents = tempi.count;
        t.signatureEvents = signatures.count;
        t.nextTempoPpq = tempi.nextPpq;
        t.nextSignaturePpq = signatures.nextPpq;
        abi::copyOut(out, t);
        return CU_SONG_OK;
    });
}

// The value can be written now: into the open group of `mod`, or as a row of its own under `titleUtf8`.
int checkRow(const std::string& mod, const char* titleUtf8)
{
    if (const Outcome o = checkCalm(); !o.ok()) return o.status;
    if (undo::groupOpenOf(mod)) return CU_SONG_OK;
    if (undo::groupOpenNow()) return CU_SONG_BUSY;
    std::u16string title;
    return titleUtf8 && undologic::utf8ToUtf16(titleUtf8, 4096, title) && !title.empty() ? CU_SONG_OK : CU_SONG_BAD_ARG;
}

// One row with what `write(written)` does (service_global_internal.h); a part of the row that is open already.
template <class F> int writeRow(const CuHost* self, const std::string& mod, const Project& project, const char* titleUtf8, F&& write)
{
    if (undo::groupBegin(self) != CU_UNDO_OK) return CU_SONG_FAILED;
    CuGlbWritten written{};
    if (const arrange::Verdict v = write(written); !v.ok()) {
        undo::groupAbort(self, 1);
        CU_LOGW("[%s] cubays.exp.song: not written: %s", mod.c_str(), v.text.c_str());
        return CU_SONG_FAILED;
    }
    if (undo::groupEnd(self, titleUtf8 ? titleUtf8 : "") != CU_UNDO_OK) return CU_SONG_FAILED;
    if (!undo::groupOpenOf(mod)) arrange::rowMade(mod, project.id, titleUtf8);
    return CU_SONG_OK;
}

int svcSetTempo(const CuHost* self, double bpm, const char* titleUtf8)
{
    std::string mod;
    bool fixed = false;
    return changing(self, mod, "setTempo", [&](const Project& project) -> int {
        if (!tempoOk(bpm)) return CU_SONG_OUT_OF_RANGE;
        if (const int no = checkWriting(mod)) return no;
        if (const int no = checkRow(mod, titleUtf8)) return no;
        fixed = arrange::tempoFixed(project.iface);
        const TempoList events = fixed ? TempoList() : tempoEvents(project.iface);
        if (!fixed && events.empty()) return CU_SONG_FAILED;
        const bool holds = fixed || events.size() == 1 || !events[1].ramp;      // up to the next change
        return holds && global::logic::sameBpm(fixed ? global::fixedTempo(project.iface) : events[0].bpm, bpm) ? kNothingToDo : CU_SONG_OK;
    }, [&](const Project& project) -> int {
        return writeRow(self, mod, project, titleUtf8, [&](CuGlbWritten& written) {
            if (!fixed) return global::writeTempo(project, 0, 0, { { 0, bpm, false } }, global::logic::After::Hold, written);
            return setFixedTempo(project.iface, bpm) ? arrange::Verdict{} : arrange::refuse(CU_ARR_FAILED, -1, "Cubase refused the fixed tempo");
        });
    });
}

int svcSetSignature(const CuHost* self, int numerator, int denominator, const char* titleUtf8)
{
    std::string mod;
    int32_t firstBar = 0;
    return changing(self, mod, "setSignature", [&](const Project& project) -> int {
        if (!signatureOk(numerator, denominator)) return CU_SONG_OUT_OF_RANGE;
        if (const int no = checkWriting(mod)) return no;
        if (const int no = checkRow(mod, titleUtf8)) return no;
        const SignatureList events = signatureEvents(project.iface);
        if (events.empty()) return CU_SONG_FAILED;
        firstBar = arrange::CubaseTimeMap(project.iface).firstBar();
        return events[0].num == numerator && events[0].den == denominator ? kNothingToDo : CU_SONG_OK;
    }, [&](const Project& project) {
        return writeRow(self, mod, project, titleUtf8, [&](CuGlbWritten& written) {
            return global::writeSignature(project, firstBar, 0, numerator, denominator, written);
        });
    });
}

int svcWorking(uint32_t* jobOut)
{
    if (!onUiThread()) return 0;
    return working(jobOut) ? 1 : 0;
}

const CuSongApi kApi = {
    CU_SONG_API_VERSION, sizeof(CuSongApi), 0, 0,
    svcTransport, svcPlay, svcStop, svcLocate, svcSetLocators, svcSetCycle,
    svcTempo, svcSetTempo, svcSetSignature,
    importAudio, render, svcWorking,
};

const void* initSong(std::string& why)
{
    if (!resolveParts([](std::string& w) { return resolveHost(w) && mixer_internal::resolve(w); }, global::resolveHost, why, g_writing)) return nullptr;
    if (!g_writing.missing.empty())
        CU_LOGW("service " CU_SVC_SONG_NAME " v%d: setTempo and setSignature unavailable: %s", CU_SONG_API_VERSION, g_writing.missing.c_str());
    return &kApi;
}

void onSongModDisconnect(const std::string& modId, bool) { forgetWorkOf(modId); }

} // namespace
} // namespace cucu::service::song

namespace cucu::service {

extern const Desc kSongService = {
    CU_SVC_SONG_NAME, CU_SONG_API_VERSION, true, song::initSong, song::onSongModDisconnect, nullptr, song::resumeInput, nullptr,
};

} // namespace cucu::service
