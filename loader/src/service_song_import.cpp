// cubays.exp.song: an audio file onto a track, a new one or one that is there, as one row of the Edit History.
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "service_song_internal.h"
#include "service_song_logic.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::song {

namespace {

namespace fs = std::filesystem;

struct Import {
    const CuHost*  self = nullptr;
    std::string    mod;
    uint64_t       project = 0;
    double         startPpq = 0;
    CuTrack        onto = nullptr;      // null: a new track
    std::u16string name;                // of the new track
    fs::path       file;
    AudioInfo      audio;
    uint32_t       tempo = CU_SONG_TEMPO_CUBASE;
};

// Renders are cleared away after a while (Cunductor's after a week): a project must not play one from there.
bool isRender(const fs::path& file)
{
    std::error_code ec;
    const fs::path real = fs::weakly_canonical(file, ec), folder = fs::weakly_canonical(rendersFolder(), ec);
    return liesIn(real.wstring(), folder.wstring());
}

bool samePlace(const Import& i) { return arrange::activeProject() && model::projectSerial() == i.project; }

// The track the file goes onto. Reads only.
Outcome findOnto(CuTrack handle, arrange::TrackRef& track)
{
    if (const arrange::Verdict v = arrange::findTrack(handle, track); !v.ok()) return { CU_SONG_GONE, v.text };
    if (track.kind != tracks::Kind::Audio) return { CU_SONG_WRONG_KIND, "an audio file goes onto an audio track only" };
    if (const arrange::Verdict v = arrange::checkLocks(track, nullptr); !v.ok()) return { CU_SONG_FAILED, v.text };
    return {};
}

// Puts `object` where `context` belongs to, as a step of the open group.
bool add(void* project, const arrange::Ref& context, arrange::Ref object)
{
    arrange::ProjectEdit step;
    if (!context || !object || !step || !step.insert(context.p, object)) return false;
    step.commit(project);
    return true;
}

// The steps of the row; `track` is the object of the one it goes onto, or null and then the new one.
Outcome write(const Import& i, void* project, void* clip, void*& track)
{
    if (!track) {
        const arrange::Ref top = arrange::contextFor(project, nullptr);
        arrange::Ref made = top ? arrange::newTrack(project, CU_TRACK_AUDIO, i.audio.channels > 1 ? 2 : 1, top.p, &i.name) : arrange::Ref();
        void* const object = made.p;
        if (!object || !add(project, top, std::move(made))) return { CU_SONG_FAILED, "Cubase did not make the track" };
        const std::vector<void*> all = arrange::allTracks(project);
        if (std::find(all.begin(), all.end(), object) == all.end()) return { CU_SONG_FAILED, "Cubase did not add the track" };
        track = object;
    }
    const arrange::Ref context = arrange::contextFor(project, track);
    arrange::Ref event = context ? newAudioEvent(context, clip, secondsAt(project, i.startPpq)) : arrange::Ref();
    void* const object = event.p;
    if (!object || !add(project, context, std::move(event)) || !arrange::isChild(track, object))
        return { CU_SONG_FAILED, "Cubase did not put the file onto the track" };
    return {};
}

Outcome import(const Import& i, CuTrack& onto)
{
    void* const project = arrange::activeProject();
    const bool copy = std::abs(projectRate(project) - i.audio.rate) > 0.5 || isRender(i.file);
    // Not in the Edit History, as with Cubase's own import: after an Undo the file is still in the Pool. A copy runs Cubase's
    // progress window, so nothing that was read before it counts after it.
    void* clip = importClip(project, i.file.u16string(), copy);
    if (!samePlace(i)) return { CU_SONG_PROJECT_CHANGED, "another project became active during the import" };
    if (!clip) return { CU_SONG_FAILED, "Cubase did not take the file into the Pool" };
    // For a copy the Pool gives back what it made from the same path before, whatever is in the file now.
    if (std::abs(clipRate(clip) - (copy ? projectRate(project) : i.audio.rate)) > 0.5 || std::abs(clipSeconds(clip) - i.audio.seconds()) > 0.05)
        return { CU_SONG_FAILED, "the Pool holds other audio under this path: give the file another name" };
    if (i.tempo == CU_SONG_TEMPO_FOLLOWS && !canFollow(clip))
        return { CU_SONG_FAILED, "Cubase does not let the clip follow the tempo: it is cut into slices, or has no tempo" };
    if (i.tempo != CU_SONG_TEMPO_CUBASE && !(clip = clipThatFollows(project, clip, i.tempo == CU_SONG_TEMPO_FOLLOWS)))
        return { CU_SONG_FAILED, "Cubase did not switch Follow Tempo of the clip" };
    std::string mod;
    if (!liveHostId(i.self, mod) || mod != i.mod) return { CU_SONG_FAILED, "the mod is gone" };

    arrange::TrackRef there;
    if (i.onto)
        if (Outcome o = findOnto(i.onto, there); !o.ok()) return o;
    if (undo::groupBegin(i.self) != CU_UNDO_OK) return { CU_SONG_FAILED, "Cubase did not open an Edit History group" };
    void* track = there.object;
    if (Outcome o = write(i, project, clip, track); !o.ok()) {
        undo::groupAbort(i.self, 1);
        return o;
    }
    const std::string title = "Import " + narrow(i.file.filename().wstring());
    if (undo::groupEnd(i.self, title.c_str()) != CU_UNDO_OK) return { CU_SONG_FAILED, "Cubase did not close the Edit History group" };
    arrange::rowMade(i.mod, i.project, title.c_str());
    onto = arrange::handleOf(track);
    if (!i.onto) arrange::rememberNewTrack(onto, i.project);    // so that trackContent can tell what came onto it since
    return {};
}

void run(const Import& i, bool quiet)
{
    Result r;
    r.audio = i.audio;
    r.outcome = quiet ? checkCalm() : inHandOutcome();
    if (!samePlace(i)) r.outcome = { CU_SONG_PROJECT_CHANGED, "another project became active before the import" };
    if (r.outcome.ok() && undo::groupOpenNow()) r.outcome = { CU_SONG_BUSY, "an Edit History group is open" };
    resumeInput();
    if (r.outcome.ok()) r.outcome = import(i, r.track);
    endWork(std::move(r));
}

} // namespace

int importAudio(const CuHost* self, const CuSongImport* what, CuSongDoneFn done, void* ctx, uint32_t* jobOut)
{
    if (jobOut) *jobOut = 0;
    std::string file;
    Import i;
    CuSongImport spec{};
    if (!onUiThread() || !self || !liveHostId(self, i.mod) || !done || !abi::copyIn(what, offsetof(CuSongImport, track), spec) || spec.tempo > CU_SONG_TEMPO_FOLLOWS || !spec.fileUtf8) return CU_SONG_BAD_ARG;
    if (spec.trackNameUtf8 && !undologic::utf8ToUtf16(spec.trackNameUtf8, 4096, i.name)) return CU_SONG_BAD_ARG;
    if (working()) return CU_SONG_BUSY;
    if (!absolutePath(spec.fileUtf8, file) || !readAudioFile(file, i.audio)) return CU_SONG_FILE;
    i.self = self;
    i.file = fs::path(widen(file)).make_preferred();
    i.startPpq = spec.startPpq;
    i.tempo = spec.tempo;
    i.onto = spec.track;
    if (i.name.empty()) i.name = i.file.stem().u16string();

    int answer = CU_SONG_FAULT;
    arrange::guarded([&] {
        arrange::Project project;
        arrange::TrackRef track;
        Outcome o = projectFor(i.mod, project);
        i.project = project.id;
        if (o.ok()) o = checkCalm();
        if (o.ok() && undo::groupOpenNow()) o.status = CU_SONG_BUSY;
        if (o.ok() && !(spec.startPpq >= 0 && spec.startPpq < arrange::projectEndPpq(project.iface))) o.status = CU_SONG_OUT_OF_RANGE;
        if (o.ok() && i.onto) o = findOnto(i.onto, track);
        answer = o.status;
    });
    if (answer != CU_SONG_OK) return answer;
    if (!beginWork(self, done, ctx, jobOut)) return CU_SONG_BAD_ARG;
    whenQuiet([i = std::move(i)](bool quiet) { run(i, quiet); });
    return CU_SONG_OK;
}

} // namespace cucu::service::song
