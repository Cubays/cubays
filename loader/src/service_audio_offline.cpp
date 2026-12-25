// cubays.exp.audio: the functions for Direct Offline Processing. A job is no part of an edit of cubays.exp.arrange: Cubase computes on a
// thread of its own and makes the row itself, so processState looks for the end and reads back what the events have by then.
#include <algorithm>
#include <map>
#include "cubase.h"
#include "log.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "service_audio_offline.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu::service::audio {

using arrange::cubaseRefused;
using arrange::g_arr;

namespace {

arrange::Apart g_offline;

// The job that runs. One at a time.
struct Run {
    std::string mod, title;
    uint64_t project = 0;
    std::vector<std::pair<CuAudioEventId, size_t>> wanted;      // its events, and how many processes each has when it has ended
    const void* command = nullptr;                              // see Job::command; only compared
    Verdict failed;                                             // it was, and Cubase is taking its row back
};
Run g_run;

struct Target { CuAudioEventId id = 0; Place at; void* event = nullptr; size_t has = 0; };

void* clipAt(const Target& t) { return clipOf(t.at.object); }

Verdict findTarget(CuAudioEventId id, int item, Target& t)
{
    Verdict v = findSoundEvent(id, t.at);
    if (v.ok()) {
        t.id = id;
        t.event = arrange::eventOfObject(t.at.object);
        if (!clipAt(t) || !offline::hasSound(t.event)) v = refuse(CU_ARR_OUT_OF_RANGE, -1, "the event shows no sound");
        else t.has = offline::listOf(clipAt(t), 0).size();
    }
    if (!v.ok()) v.item = item;
    return v;
}

// `plan(project, title, run)`: checks, then starts. What it refuses is what lastError tells, as at begin.
template <class F> int begin(const CuHost* self, const char* titleUtf8, F&& plan)
{
    std::string mod;
    if (!arrange::caller(self, mod)) return CU_ARR_BAD_ARG;
    if (arrange::isOpen(mod)) return CU_ARR_BUSY;             // the edit of the mod goes on
    Project project;
    std::u16string title;
    Verdict v = g_offline.check();
    if (v.ok()) v = arrange::checkStart(mod, 0, project);
    if (v.ok() && !arrange::textOk(titleUtf8, title)) v = refuse(CU_ARR_BAD_ARG, -1, "no title, or one that is not UTF-8");
    if (v.ok() && offline::busy()) v = refuse(CU_ARR_BUSY, -1, "Cubase still computes another process");
    Run run{ mod, titleUtf8 ? titleUtf8 : "", project.id };
    if (v.ok() && !arrange::guarded([&] { v = plan(project, title, run); })) v = refuse(CU_ARR_FAULT, -1, "Cubase faulted while the process was made");
    g_arr.edits.forget(mod);
    if (v.ok()) {
        g_run = std::move(run);
    } else {
        g_arr.edits.refused(mod, v, /*nothingLeft=*/true);
        CU_LOGI("[%s] audio: process refused, item %d (%d): %s", mod.c_str(), v.item, v.status, v.text.c_str());
    }
    return v.status;
}

// Every event first gets a clip that is its own, `make(job, target)` its commands then.
template <class F> Verdict start(const Project& project, const std::u16string& title, const std::vector<Target>& targets, Run& run, F&& make)
{
    offline::Job job;
    void* root = nullptr;
    for (const Target& t : targets) {
        const Context c(project.iface, t.at.track.object);
        root = c ? c.root() : nullptr;
        if (!root || !job.ownClip(t.event, clipAt(t), c)) return cubaseRefused("give the event a clip of its own");
    }
    for (size_t i = 0; i < targets.size(); ++i)
        if (!make(job, targets[i])) return cubaseRefused("prepare the process", static_cast<int>(i));
    run.command = job.command();
    return job.start(root, title) ? Verdict{} : cubaseRefused("begin the process");
}

int reading(const char* what, CuAudioEventId event, auto&& read)
{
    return arrange::reading(what, [&](const Project&) -> int {
        Place at;
        if (Verdict v = g_offline.check(); !v.ok()) return v.status;
        if (Verdict v = findEvent(event, at); !v.ok()) return v.status;
        void* const clip = kindOf(at.object) == CU_AUDIO_EVENT ? clipOf(at.object) : nullptr;
        return clip ? read(clip) : CU_ARR_WRONG_KIND;
    });
}

// Whether every event has what it was to get.
bool allThere()
{
    for (const auto& [id, count] : g_run.wanted) {
        Place at;
        if (!findEvent(id, at).ok()) return false;
        const std::vector<CuAudioProcess> is = offline::listOf(clipOf(at.object), 0);
        if (is.size() != count || std::any_of(is.begin(), is.end(), [](const CuAudioProcess& p) { return (p.flags & CU_AUDIO_PROCESS_NOT_DONE) != 0; })) return false;
    }
    return true;
}

} // namespace

void resolveOffline()
{
    g_offline.look([](std::string& why) {
        const Verdict shapes = canShape();
        if (!shapes.ok()) why = shapes.text;
        return shapes.ok() && offline::resolve(why);
    });
}

int readProcesses(CuAudioEventId event, CuAudioProcess* out, int cap)
{
    if (cap < 0 || (out && cap && !abi::sizeOk(out, sizeof(CuAudioProcess)))) return CU_ARR_BAD_ARG;
    return reading("processList", event, [&](void* clip) -> int {
        const std::vector<CuAudioProcess> all = offline::listOf(clip, readClip(clip).sampleRate);
        const uint32_t size = out && cap ? out->structSize : 0;
        for (size_t i = 0; size && i < all.size() && i < static_cast<size_t>(cap); ++i) {
            auto* place = reinterpret_cast<CuAudioProcess*>(reinterpret_cast<char*>(out) + i * size);
            place->structSize = size;
            abi::copyOut(place, all[i]);
        }
        return static_cast<int>(all.size());
    });
}

int readProcessShape(CuAudioEventId event, int index, int* kind, CuAudioShapePoint* out, int cap)
{
    if (cap < 0 || index < 0) return CU_ARR_BAD_ARG;
    return reading("processShape", event, [&](void* clip) -> int {
        const Ref shape = offline::shapeAt(clip, index);
        if (!shape) return CU_ARR_WRONG_KIND;
        const std::vector<logic::ShapePoint> points = pointsOf(shape.p);
        if (kind) *kind = kindOfShape(shape.p);
        for (size_t i = 0; out && i < points.size() && i < static_cast<size_t>(cap); ++i) out[i] = { points[i].x, points[i].y };
        return static_cast<int>(points.size());
    });
}

int readAlgorithm(int index, char* nameUtf8, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("processAlgorithm", [&](const Project&) -> int {
        if (Verdict v = g_offline.check(); !v.ok()) return v.status;
        const std::vector<std::string> all = offline::algorithms();
        if (nameUtf8 && cap) abi::copyUtf8Z(nameUtf8, static_cast<size_t>(cap), index >= 0 && static_cast<size_t>(index) < all.size() ? all[static_cast<size_t>(index)] : std::string());
        return static_cast<int>(all.size());
    });
}

int runProcesses(const CuHost* self, const CuAudioEventId* events, int eventCount, const CuAudioProcess* processes, int processCount, const char* titleUtf8)
{
    return begin(self, titleUtf8, [&](const Project& project, const std::u16string& title, Run& run) -> Verdict {
        if (!events || eventCount < 1 || eventCount > CU_AUDIO_EVENTS_MAX) return refuse(CU_ARR_BAD_ARG, -1, "no events");
        if (!processes || processCount < 1 || processCount > CU_AUDIO_PROCESSES_MAX) return refuse(CU_ARR_BAD_ARG, -1, "1 to %d processes", CU_AUDIO_PROCESSES_MAX);
        if (const int twice = arrange::logic::firstDuplicate({ events, events + eventCount }); twice >= 0) return refuse(CU_ARR_BAD_ARG, twice, "the same event is named twice");
        std::vector<CuAudioProcess> wanted(static_cast<size_t>(processCount));
        for (int i = 0; i < processCount; ++i) {
            const auto* p = reinterpret_cast<const CuAudioProcess*>(reinterpret_cast<const char*>(processes) + static_cast<size_t>(i) * processes->structSize);
            if (!abi::copyIn(p, sizeof(CuAudioProcess), wanted[i])) return refuse(CU_ARR_BAD_ARG, i, "structSize");
            wanted[i].algorithmUtf8[sizeof wanted[i].algorithmUtf8 - 1] = 0;
            if (Verdict v = logic::checkProcess(wanted[i], i); !v.ok()) return v;
        }
        std::vector<Target> targets(static_cast<size_t>(eventCount));
        std::map<const void*, std::vector<Ref>> made;                       // per event: a process knows the sound it is for
        for (int i = 0; i < eventCount; ++i) {
            Target& t = targets[i];
            if (Verdict v = findTarget(events[i], i, t); !v.ok()) return v;
            for (int k = 0; k < processCount; ++k) {
                Ref process = offline::newProcess(wanted[k]);
                if (!process) return wanted[k].algorithmUtf8[0] ? refuse(CU_ARR_BAD_ARG, k, "Cubase has no algorithm \"%s\"", wanted[k].algorithmUtf8) : cubaseRefused("make the process", k);
                std::string why;
                if (!offline::canRun(process.p, t.event, clipAt(t), why)) return refuse(CU_ARR_WRONG_KIND, i, "%s", why.empty() ? "Cubase cannot use this process here" : why.c_str());
                if (wanted[k].kind == CU_AUDIO_PROCESS_FLIP && offline::channelsOf(clipAt(t)) != 2) return refuse(CU_ARR_WRONG_KIND, i, "Stereo Flip needs a stereo clip");
                made[t.event].push_back(std::move(process));
            }
            run.wanted.emplace_back(t.id, t.has + static_cast<size_t>(processCount));
        }
        return start(project, title, targets, run, [&](offline::Job& job, const Target& t) { return job.add(t.event, clipAt(t), made[t.event]); });
    });
}

int dropProcesses(const CuHost* self, const CuAudioProcessAt* which, int count, const char* titleUtf8)
{
    return begin(self, titleUtf8, [&](const Project& project, const std::u16string& title, Run& run) -> Verdict {
        if (!which || count < 1 || count > CU_AUDIO_EVENTS_MAX) return refuse(CU_ARR_BAD_ARG, -1, "no processes");
        std::vector<Target> targets;
        std::map<CuAudioEventId, std::vector<uint32_t>> indexes;
        for (int i = 0; i < count; ++i) {
            std::vector<uint32_t>& of = indexes[which[i].event];
            if (of.empty()) {
                targets.emplace_back();
                if (Verdict v = findTarget(which[i].event, i, targets.back()); !v.ok()) return v;
            }
            const auto t = std::find_if(targets.begin(), targets.end(), [&](const Target& x) { return x.id == which[i].event; });
            if (which[i].index < 0 || static_cast<size_t>(which[i].index) >= t->has) return refuse(CU_ARR_OUT_OF_RANGE, i, "the event has %d processes", static_cast<int>(t->has));
            const auto index = static_cast<uint32_t>(which[i].index);
            if (std::find(of.begin(), of.end(), index) != of.end()) return refuse(CU_ARR_BAD_ARG, i, "the same process is named twice");
            of.push_back(index);
        }
        for (const Target& t : targets) {
            std::sort(indexes[t.id].begin(), indexes[t.id].end());
            run.wanted.emplace_back(t.id, t.has - indexes[t.id].size());
        }
        return start(project, title, targets, run, [&](offline::Job& job, const Target& t) { return job.drop(t.event, clipAt(t), indexes[t.id]); });
    });
}

int processState(const CuHost* self, uint64_t* rowOut)
{
    if (rowOut) *rowOut = 0;
    std::string mod;
    if (!arrange::caller(self, mod)) return CU_ARR_BAD_ARG;
    const bool runs = !g_run.mod.empty() && g_run.mod == mod;
    Verdict v;
    bool ended = false;
    undo::HistoryRow row;
    const bool ok = arrange::guarded([&] {
        if (!g_offline.check().ok()) { ended = true; return; }
        Project project;
        if (runs) v = arrange::findProject(mod, project);
        if (runs && v.ok() && project.id != g_run.project) v = refuse(CU_ARR_PROJECT_CHANGED, -1, "another project is active now");
        ended = !v.ok() || !offline::busy();
        if (!runs || !v.ok() || !ended) return;
        row = undo::rowOf(g_run.command);
        v = g_run.failed;
        if (!v.ok() || !(offline::lastFailed() || !allThere())) return;
        v = cubaseRefused("finish the process");
        bool waits = false;
        if (row.done && row.action && undo::undoRows({ row.action }, waits) == 1) g_run.failed = v, ended = false;     // Cubase computes that too
    });
    if (!ok) v = refuse(CU_ARR_FAULT, -1, "Cubase faulted while its state was read");
    else if (!ended) return CU_AUDIO_WORKING;
    if (!runs) return ok ? CU_ARR_NO_EDIT : v.status;

    const Run run = std::exchange(g_run, {});
    if (v.ok()) {
        if (rowOut && row.action) *rowOut = g_arr.rows.add(mod, run.project, row.action, row.title);
        return CU_ARR_OK;
    }
    const bool nothingLeft = v.status == CU_ARR_FAILED && !(row.action && row.done);
    g_arr.edits.forget(mod);
    g_arr.edits.refused(mod, v, nothingLeft);
    CU_LOGE("[%s] audio: %s (%d), taken back %d", mod.c_str(), v.text.c_str(), v.status, nothingLeft);
    return v.status;
}

} // namespace cucu::service::audio
