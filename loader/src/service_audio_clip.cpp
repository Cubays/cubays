// cubays.exp.audio: the clip an event shows, as the Definition section of the Sample Editor has it: Follow Tempo (Musical Mode), its
// tempo, its time signature, its length in bars. All of it belongs to the clip and counts for every event that shows it.
#include <utility>
#include "cubase.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "service_audio_internal.h"
#include "service_checks.h"
#include "symbols.h"

namespace cucu::service::audio {

using arrange::cubaseRefused;
using logic::Definition;

namespace {

struct {
    int32_t iaudioClip, projectEdit, macroSize, tempoSize, signatureSize, beatsSize;
} O;
arrange::Apart g_clip;

bool resolve(std::string& why)
{
    const char* const symbols[] = { "Cubase::operatorNew", "PProjectEdit::addCommand", "PAudioClip::setFollowTempo", "MMacroCommand::ctor", "PAudioClip::grid",
                                    "PAudioClip::slices", "PAudioClip::signature", "PAudioClip::lengthInBars", "MGridBaseTempoCommand::ctor",
                                    "PAudioSignatureCommand::ctor", "PAudioBeatsCommand::ctor" };
    if (!sym::allResolved(symbols, std::size(symbols), why)) { why = "missing symbols: " + why; return false; }
    return requireOff("PAudioClip.iaudioClip", O.iaudioClip, why) && requireOff("PProjectEdit.iface", O.projectEdit, why) && requireOff("MMacroCommand.size", O.macroSize, why) &&
           requireOff("MGridBaseTempoCommand.size", O.tempoSize, why) && requireOff("PAudioSignatureCommand.size", O.signatureSize, why) &&
           requireOff("PAudioBeatsCommand.size", O.beatsSize, why);
}

void* memory(int32_t size) { return sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(size)); }

bool commit(void* project, void* command)
{
    arrange::ProjectEdit step;
    if (!step) return false;
    sym::fn<void(__fastcall*)(void*, void*)>("PProjectEdit::addCommand")(static_cast<char*>(step.iface()) - O.projectEdit, command);
    step.commit(project);
    return true;
}

bool setTempo(void* project, void* clip, double bpm)
{
    void* const grid = sym::fn<void*(__fastcall*)(void*, uint8_t)>("PAudioClip::grid")(clip, 1);
    return grid && commit(project, sym::fn<void*(__fastcall*)(void*, void*, void*, float, uint8_t)>("MGridBaseTempoCommand::ctor")(memory(O.tempoSize), grid, clip, static_cast<float>(bpm), 0));
}
using PairCommand = void*(__fastcall*)(void*, void*, int32_t, int32_t);
bool setSignature(void* project, void* clip, int numerator, int denominator)
{
    return commit(project, sym::fn<PairCommand>("PAudioSignatureCommand::ctor")(memory(O.signatureSize), clip, numerator, denominator));
}
bool setLength(void* project, void* clip, int bars, int beats)
{
    return commit(project, sym::fn<PairCommand>("PAudioBeatsCommand::ctor")(memory(O.beatsSize), clip, bars, beats));
}
bool setMusical(void* project, void* clip, bool on)
{
    Ref steps(sym::fn<void*(__fastcall*)(void*)>("MMacroCommand::ctor")(memory(O.macroSize)));
    if (!sym::fn<uint8_t(__fastcall*)(void*, void*, uint8_t)>("PAudioClip::setFollowTempo")(clip, steps.p, on ? 1 : 0)) return false;
    return commit(project, std::exchange(steps.p, nullptr));       // the edit takes the reference
}

} // namespace

void resolveClips() { g_clip.look(resolve); }

Definition definitionOf(void* clip)
{
    Definition d;
    if (!g_clip.check().ok()) return d;
    using Pair = uint8_t(__fastcall*)(void*, int32_t*, int32_t*);
    sym::fn<Pair>("PAudioClip::signature")(static_cast<char*>(clip) + O.iaudioClip, &d.numerator, &d.denominator);
    sym::fn<Pair>("PAudioClip::lengthInBars")(clip, &d.bars, &d.beats);
    d.sliced = sym::fn<void*(__fastcall*)(void*)>("PAudioClip::slices")(clip) != nullptr;
    return d;
}

int editClip(const CuHost* self, CuAudioEventId event, const CuAudioClipChange* wanted)
{
    return arrange::editing(self, [&](const Project& project, arrange::Edits::Edit&) -> Verdict {
        CuAudioClipChange want{};
        Place at;
        if (Verdict v = g_clip.check(); !v.ok()) return v;
        if (!abi::copyIn(wanted, sizeof(CuAudioClipChange), want)) return refuse(CU_ARR_BAD_ARG, -1, "nothing to change");
        if (Verdict v = findEvent(event, at); !v.ok()) return v;
        void* const clip = kindOf(at.object) == CU_AUDIO_EVENT ? clipOf(at.object) : nullptr;
        if (!clip) return refuse(CU_ARR_WRONG_KIND, -1, "not possible with an audio part");
        const bool musical = want.musical != 0;
        const double bpm = readClip(clip).bpm;
        const Definition is = definitionOf(clip);
        if (Verdict v = logic::checkClip(want, inMusicalMode(clip), bpm, is); !v.ok()) return v;

        if ((want.fields & CU_AUDIO_CLIP_SIGNATURE) && (want.numerator != is.numerator || want.denominator != is.denominator)) {
            if (!setSignature(project.iface, clip, want.numerator, want.denominator)) return cubaseRefused("set the time signature of the clip");
            const Definition now = definitionOf(clip);
            if (now.numerator != want.numerator || now.denominator != want.denominator) return cubaseRefused("set the time signature of the clip");
        }
        if ((want.fields & CU_AUDIO_CLIP_BPM) && !logic::sameTempo(bpm, want.bpm) && (!setTempo(project.iface, clip, want.bpm) || !logic::sameTempo(readClip(clip).bpm, want.bpm)))
            return cubaseRefused("set the tempo of the clip");
        if (want.fields & CU_AUDIO_CLIP_LENGTH) {
            if (!setLength(project.iface, clip, want.bars, want.beats)) return cubaseRefused("set the length of the clip in bars");
            const Definition now = definitionOf(clip);
            if (now.bars != want.bars || now.beats != want.beats) return cubaseRefused("set the length of the clip in bars");
            if (Verdict v = logic::checkTempo(readClip(clip).bpm); !v.ok()) return v;
        }
        if ((want.fields & CU_AUDIO_CLIP_MODE) && inMusicalMode(clip) != musical && (!setMusical(project.iface, clip, musical) || inMusicalMode(clip) != musical))
            return cubaseRefused(musical ? "switch Musical Mode on" : "switch Musical Mode off");
        return {};
    });
}

} // namespace cucu::service::audio
