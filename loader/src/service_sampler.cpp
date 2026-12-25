// Core service "cubays.exp.sampler" v1 (sdk/include/cubays/service_sampler.h): the table, the reads and the edits. Cubase keeps no
// Undo for the sound and the controls of a Sampler Track, so every edit adds a step of its own to the open edit of
// cubays.exp.arrange. The calls into the plug-in: service_sampler_host.cpp.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_logic.h"
#include "service_sampler_internal.h"
#include "service_song_internal.h"
#include "symbols.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu::service::sampler {

namespace {

constexpr uint32_t kShiftFirst = 90, kShiftLast = 93;      // "Amp Env Attack" .. "Amp Env Release" of the plug-in, 0.5: no change

Verdict findSamplerTrack(CuTrack track, TrackRef& out)
{
    if (Verdict v = arrange::findTrack(track, out); !v.ok()) return v;
    return out.kind == tracks::Kind::Sampler ? Verdict{} : refuse(CU_ARR_WRONG_KIND, -1, "this is no Sampler Track");
}
Verdict noPlugin() { return refuse(CU_ARR_FAILED, -1, "Cubase does not give the Sampler Track's instrument"); }
Verdict notHere(const char* what) { return refuse(CU_SAMPLER_NOT_HERE, -1, "this Sampler Track has no \"%s\"", what); }

// ------------------------------------------------------------------ reading
int svcSoundInfo(CuTrack track, CuSamplerSound* out)
{
    if (!abi::sizeOk(out, sizeof(CuSamplerSound))) return CU_ARR_BAD_ARG;
    std::string file;
    CuSamplerSound full{};
    const int status = arrange::reading("soundInfo", [&](const Project&) -> int {
        TrackRef at;
        if (Verdict v = findSamplerTrack(track, at); !v.ok()) return v.status;
        const Sampler s(at.handle);
        if (!s) return noPlugin().status;
        file = s.file();
        if (file.empty()) return CU_ARR_OK;
        full.flags = CU_SAMPLER_LOADED | (s.fileMissing() ? CU_SAMPLER_MISSING : 0u);
        return CU_ARR_OK;
    });
    if (status != CU_ARR_OK) return status;
    if (song::AudioInfo audio; !file.empty() && song::readAudioFile(file, audio)) {
        full.frames = audio.frames;
        full.sampleRate = audio.rate;
        full.seconds = audio.seconds();
        full.channels = audio.channels;
    }
    if (file.size() < sizeof full.fileUtf8) abi::copyUtf8Z(full.fileUtf8, sizeof full.fileUtf8, file);
    abi::copyOut(out, full);
    return CU_ARR_OK;
}

// Runs `f(sampler, control)` for a control the plug-in has.
template <class F> int readingControl(const char* what, CuTrack track, int control, F&& f)
{
    const logic::Control* c = logic::controlOf(control);
    if (!c) return CU_ARR_BAD_ARG;
    return arrange::reading(what, [&](const Project&) -> int {
        TrackRef at;
        if (Verdict v = findSamplerTrack(track, at); !v.ok()) return v.status;
        const Sampler s(at.handle);
        if (!s) return noPlugin().status;
        return s.has(*c) ? f(s, *c) : CU_SAMPLER_NOT_HERE;
    });
}

int svcControlInfo(CuTrack track, int control, CuSamplerValue* out)
{
    if (!abi::sizeOk(out, sizeof(CuSamplerValue))) return CU_ARR_BAD_ARG;
    return readingControl("controlInfo", track, control, [&](const Sampler& s, const logic::Control& c) -> int {
        const logic::Range range = s.rangeOf(c);
        CuSamplerValue full{};
        full.control = c.control;
        full.unit = c.unit;
        full.value = s.get(c);
        full.min = range.min;
        full.max = range.max;
        abi::copyUtf8Z(full.textUtf8, sizeof full.textUtf8, s.textOf(c, full.value));
        abi::copyOut(out, full);
        return CU_ARR_OK;
    });
}

int svcControlChoice(CuTrack track, int control, int value, char* buf, int cap)
{
    if (buf && cap > 0) buf[0] = '\0';
    return readingControl("controlChoice", track, control, [&](const Sampler& s, const logic::Control& c) -> int {
        if (c.unit != CU_SAMPLER_CHOICE) return CU_ARR_BAD_ARG;
        const logic::Range range = s.rangeOf(c);
        if (value < range.min || value > range.max) return CU_ARR_OUT_OF_RANGE;
        return abi::textOut(s.textOf(c, value), buf, cap);
    });
}

int svcEnvelopeInfo(CuTrack track, CuSamplerEnvelope* out)
{
    if (!abi::sizeOk(out, sizeof(CuSamplerEnvelope))) return CU_ARR_BAD_ARG;
    return arrange::reading("envelopeInfo", [&](const Project&) -> int {
        TrackRef at;
        if (Verdict v = findSamplerTrack(track, at); !v.ok()) return v.status;
        const Sampler s(at.handle);
        if (!s) return noPlugin().status;
        logic::Envelope e;
        if (!s.readEnvelope(e)) return CU_SAMPLER_NOT_HERE;
        const logic::Adsr a = logic::adsrOf(e);
        CuSamplerEnvelope full{};
        if (!a.exact) full.flags |= CU_SAMPLER_ENVELOPE_DRAWN;
        for (uint32_t p = kShiftFirst; p <= kShiftLast; ++p)
            if (std::fabs(s.get(p) - 0.5) > 1e-4) full.flags |= CU_SAMPLER_ENVELOPE_SHIFTED;
        full.attack = a.attack;
        full.decay = a.decay;
        full.sustain = a.sustain;
        full.release = a.release;
        abi::copyOut(out, full);
        return CU_ARR_OK;
    });
}

// ------------------------------------------------------------------ the steps for Undo
// A step finds its track again each time: the track object is the one Undo itself keeps, its plug-in is a new one after the
// track went and came back. `project` is the one whose history the step is in, so it is there when the step is called.
struct Step {
    void* project = nullptr;
    void* track = nullptr;
    virtual ~Step() = default;
    virtual bool go(Sampler& s, bool redo) const = 0;
};
struct SoundStep final : Step {
    State before, after;
    bool go(Sampler& s, bool redo) const override { return s.write(redo ? after : before); }
};
struct ControlStep final : Step {
    Values before, after;
    bool go(Sampler& s, bool redo) const override { return s.set(redo ? after : before); }
};
struct EnvelopeStep final : Step {
    logic::Envelope before, after;
    bool go(Sampler& s, bool redo) const override { return s.writeEnvelope(redo ? after : before); }
};

int run(void* data, bool redo)
{
    const Step& step = *static_cast<const Step*>(data);
    const std::vector<void*> all = arrange::allTracks(step.project);
    if (std::find(all.begin(), all.end(), step.track) != all.end()) {
        Sampler s(arrange::handleOf(step.track));
        if (s && step.go(s, redo)) return 0;
    }
    CU_LOGW("sampler: %s of a step did not find its Sampler Track", redo ? "Redo" : "Undo");
    return 0;                                                       // the other steps of the row still have to be done
}
int  undoStep(void* data, size_t) { return run(data, false); }
int  redoStep(void* data, size_t) { return run(data, true); }
void freeStep(void* data, size_t) { delete static_cast<Step*>(data); }

// The change is made already. False: it cannot be undone, so it is taken back here.
Verdict keepStep(const CuHost* self, const Project& project, const TrackRef& at, Sampler& s, std::unique_ptr<Step> step)
{
    step->project = project.iface;
    step->track = at.object;
    if (undo::push(self, nullptr, step.get(), 0, undoStep, redoStep, freeStep) == CU_UNDO_OK) { step.release(); return {}; }
    step->go(s, false);
    return refuse(CU_ARR_FAILED, -1, "Cubase did not take the step into its Edit History");
}

// ------------------------------------------------------------------ editing
int editSampler(const CuHost* self, CuTrack track, const std::function<Verdict(const Project&, const TrackRef&, Sampler&)>& body)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        TrackRef at;
        if (Verdict v = findSamplerTrack(track, at); !v.ok()) return v;
        if (arrange::isLocked(at.object)) return refuse(CU_ARR_LOCKED, -1, "the track is locked or frozen");
        Sampler s(at.handle);
        return s ? body(project, at, s) : noPlugin();
    });
}

int svcSoundLoad(const CuHost* self, CuTrack track, const char* fileUtf8)
{
    return editSampler(self, track, [&](const Project& project, const TrackRef& at, Sampler& s) -> Verdict {
        std::string path;
        std::u16string wide;
        if (!song::absolutePath(fileUtf8, path) || !undologic::utf8ToUtf16(fileUtf8, 4096, wide)) return refuse(CU_ARR_BAD_ARG, -1, "the file has to be named with its full path, in UTF-8");
        auto step = std::make_unique<SoundStep>();
        if (!s.read(step->before)) return refuse(CU_ARR_FAILED, -1, "the Sampler Track does not say what it has now");
        const Sampler::Loaded loaded = s.load(wide, step->after);
        if (loaded != Sampler::Loaded::Yes) s.write(step->before);          // the plug-in puts its values back before it opens the file
        if (loaded == Sampler::Loaded::Refused) return refuse(CU_SAMPLER_FILE_REFUSED, -1, "the Sampler Track does not take \"%s\": it is not there, or not WAV or AIFF", fileUtf8);
        if (loaded == Sampler::Loaded::NotTaken)
            return refuse(CU_SAMPLER_NOT_TAKEN, -1, "the Sampler Track did not take the sound in, so the old one is back: Cubase has paused its audio. Try again in a later turn of the UI thread");
        return keepStep(self, project, at, s, std::move(step));
    });
}

int svcControlsSet(const CuHost* self, CuTrack track, const CuSamplerSet* sets, int count)
{
    return editSampler(self, track, [&](const Project& project, const TrackRef& at, Sampler& s) -> Verdict {
        if (!sets || count < 1 || count > CU_SAMPLER_SETS_MAX) return refuse(CU_ARR_BAD_ARG, -1, "from 1 to %d values at once", CU_SAMPLER_SETS_MAX);
        auto step = std::make_unique<ControlStep>();
        for (int i = 0; i < count; ++i) {
            const logic::Control* c = logic::controlOf(sets[i].control);
            if (!c) return refuse(CU_ARR_BAD_ARG, i, "%d is no CuSamplerControl", sets[i].control);
            if (std::any_of(step->after.begin(), step->after.end(), [&](const auto& other) { return other.first == c; })) return refuse(CU_ARR_BAD_ARG, i, "%s is there twice", c->title);
            if (!s.has(*c)) return notHere(c->title);
            if (Verdict v = logic::checkValue(*c, s.rangeOf(*c), sets[i].value, i); !v.ok()) return v;
            step->before.emplace_back(c, s.get(*c));
            step->after.emplace_back(c, sets[i].value);
        }
        const auto takeBack = [&](Verdict why) { step->go(s, false); return why; };
        if (!s.set(step->after)) return takeBack(refuse(CU_ARR_FAILED, -1, "the Sampler Track does not take the values"));
        // One that depends on another (the start of a loop and its end) is only sure when all of them are in.
        for (size_t i = 0; i < step->after.size(); ++i) {
            const auto& [control, wanted] = step->after[i];
            if (const double now = s.get(*control); !logic::same(*control, now, wanted))
                return takeBack(refuse(CU_ARR_OUT_OF_RANGE, static_cast<int>(i), "the Sampler Track makes %g of %g for %s", now, wanted, control->title));
        }
        const logic::Control &start = *logic::controlOf(CU_SAMPLER_START), &end = *logic::controlOf(CU_SAMPLER_END);
        const bool moved = std::any_of(step->after.begin(), step->after.end(), [&](const auto& c) { return c.first == &start || c.first == &end; });
        if (moved && s.get(start) >= s.get(end)) return takeBack(refuse(CU_ARR_OUT_OF_RANGE, -1, "the sound would start at its end or behind it, and not be heard"));
        return keepStep(self, project, at, s, std::move(step));
    });
}

int svcEnvelopeSet(const CuHost* self, CuTrack track, const CuSamplerEnvelope* envelope)
{
    return editSampler(self, track, [&](const Project& project, const TrackRef& at, Sampler& s) -> Verdict {
        CuSamplerEnvelope want{};
        if (!abi::copyIn(envelope, sizeof(CuSamplerEnvelope), want)) return refuse(CU_ARR_BAD_ARG, -1, "no envelope");
        const logic::Adsr adsr{ want.attack, want.decay, want.sustain, want.release };
        if (Verdict v = logic::checkAdsr(adsr); !v.ok()) return v;
        auto step = std::make_unique<EnvelopeStep>();
        if (!s.readEnvelope(step->before)) return notHere("Amp Env Points");
        step->after = logic::envelopeOf(adsr);
        if (!s.writeEnvelope(step->after)) return refuse(CU_ARR_FAILED, -1, "the Sampler Track does not take the envelope");
        return keepStep(self, project, at, s, std::move(step));
    });
}

int svcStateGet(CuTrack track, void* buf, int cap)
{
    logic::Bytes state;
    const int status = arrange::reading("stateGet", [&](const Project&) -> int {
        TrackRef at;
        if (Verdict v = findSamplerTrack(track, at); !v.ok()) return v.status;
        const Sampler s(at.handle);
        return s && s.kept(state) ? CU_ARR_OK : noPlugin().status;
    });
    if (status != CU_ARR_OK) return status;
    if (buf && cap >= static_cast<int>(state.size())) std::memcpy(buf, state.data(), state.size());
    return static_cast<int>(state.size());
}

int svcStateSet(const CuHost* self, CuTrack track, const void* data, int size)
{
    return editSampler(self, track, [&](const Project& project, const TrackRef& at, Sampler& s) -> Verdict {
        if (!data || size <= 0) return refuse(CU_ARR_BAD_ARG, -1, "no state");
        auto step = std::make_unique<SoundStep>();
        if (!s.read(step->before)) return refuse(CU_ARR_FAILED, -1, "the Sampler Track does not say what it has now");
        if (!s.fromKept(data, static_cast<size_t>(size), step->after)) return refuse(CU_SAMPLER_OTHER_STATE, -1, "this is no state of this kind of Sampler Track");
        if (!s.write(step->after)) {
            s.write(step->before);
            return refuse(CU_ARR_FAILED, -1, "the Sampler Track does not take the state");
        }
        return keepStep(self, project, at, s, std::move(step));
    });
}

int svcSettleMs(CuTrack track)
{
    int ms = 0;
    const int status = arrange::reading("settleMs", [&](const Project&) -> int {
        TrackRef at;
        if (Verdict v = findSamplerTrack(track, at); !v.ok()) return v.status;
        const Sampler s(at.handle);
        if (!s) return noPlugin().status;
        ms = static_cast<int>(s.settleMs());
        return CU_ARR_OK;
    });
    return status == CU_ARR_OK ? ms : status;
}

CuSamplerApi g_api = {
    CU_SAMPLER_API_VERSION, sizeof(CuSamplerApi), 0, 0,
    svcSoundInfo, svcControlInfo, svcControlChoice, svcEnvelopeInfo,
    svcSoundLoad, svcControlsSet, svcEnvelopeSet,
    svcStateGet, svcStateSet, svcSettleMs,
};

const void* initSampler(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map not trusted"; return nullptr; }
    return arrange::resolveHost(why) && resolveHost(why) ? &g_api : nullptr;
}

} // namespace
} // namespace cucu::service::sampler

namespace cucu::service {

extern const Desc kSamplerService = {
    CU_SVC_SAMPLER_NAME, CU_SAMPLER_API_VERSION, true, sampler::initSampler, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
