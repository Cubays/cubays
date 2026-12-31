// cubays.exp.song: a range of the mix, or of chosen tracks, to a WAV file: Cubase's own export of the output, as cubays.exp.mixdown
// starts it, or where that is not known the request "ExportMix" of Cubase's project plug-in, which has only 44100 Hz and 16 bit. The
// render is Cubase's own, with its progress window: nothing here runs while it does. What is touched for it
// (solo, transport) goes back when Cubase has answered, whatever the answer was. The order of the solo buttons, and that a
// missing file means a cancel, follows johannhartmann/cubase-mcp (Apache-2.0), read as documentation.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <cubays/service_mixdown.h>
#include "cubase.h"
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_mixdown_host.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "service_song_internal.h"
#include "service_song_logic.h"
#include "service_song_place.h"
#include "undo.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::song {

namespace {

namespace mi = mixer_internal;
namespace fs = std::filesystem;

constexpr ULONGLONG kStopMs = 2000;       // the longest wait for playing to have stopped
constexpr ULONGLONG kSettleMs = 150;      // Cubase hands some edits to its audio engine only on its next idle pass
constexpr int kMaxTracks = 4096;

struct Channel { void* device = nullptr; SoloWas was; };      // the device only to compare with: it may be gone
struct Render {
    uint64_t project = 0;
    double   start = 0, seconds = 0;
    fs::path target;
    std::vector<CuTrack> tracks;
    int      muted = 0;
    std::vector<CuTrack> others;          // heard with them
    // as it was before
    bool     touched = false;
    std::vector<Channel> channels;        // empty: the whole mix, no solo button is touched
    bool     moved = false;               // from here on: where the transport stood
    double   position = 0, left = 0, right = 0;
    bool     cycle = false;
};

// The channel whose solo button a render may press: any but an input or output, whose solo follows what feeds them.
mi::Channel soloChannel(void* device)
{
    const mi::Channel ch = mi::channelOfDevice(device);
    const bool usable = ch.dev && !ch.midi && !cb::isTypeOfCached(device, "VSTOutputChannel") && !cb::isTypeOfCached(device, "VSTInputChannel") &&
                        mi::valueOf(ch, CU_MIX_SOLO);
    return usable ? ch : mi::Channel{};
}
bool soloOn(const mi::Channel& ch) { return mi::read(ch, CU_MIX_SOLO) != 0; }

// The named tracks: all there, with a channel, and at least one that is not muted. `wanted`: the channels to solo.
Outcome lookAtTracks(const std::vector<CuTrack>& tracks, std::vector<void*>& wanted, int& muted)
{
    muted = 0;
    for (CuTrack t : tracks) {
        arrange::TrackRef ref;
        if (!arrange::findTrack(t, ref).ok()) return { CU_SONG_GONE, "a track is not in the active project" };
        const mi::Channel ch = soloChannel(mi::channelDeviceOfTrack(t));
        if (!ch.dev) return { CU_SONG_WRONG_KIND, "a track has no audio channel to solo" };
        if (mi::soloState(ch).ownMute) ++muted;
        else if (std::find(wanted.begin(), wanted.end(), ch.dev) == wanted.end()) wanted.push_back(ch.dev);
    }
    return wanted.empty() ? Outcome{ CU_SONG_MUTED, "every named track is muted" } : Outcome{};
}

void press(const std::vector<Channel>& channels, const std::vector<SoloStep>& steps)
{
    struct Ctx { const std::vector<Channel>& channels; const std::vector<SoloStep>& steps; } ctx{ channels, steps };
    mi::withoutLinks([](void* p) {
        const Ctx& c = *static_cast<Ctx*>(p);
        std::vector<void*> now;
        mi::audioChannels(now);
        for (const SoloStep& s : c.steps) {
            void* device = c.channels[s.channel].device;
            if (std::find(now.begin(), now.end(), device) == now.end()) continue;
            const mi::Channel ch = soloChannel(device);
            if (ch.dev && soloOn(ch) != s.on) mi::write(ch, CU_MIX_SOLO, s.on);
        }
    }, &ctx);
}

std::vector<CuTrack> soloedBeside(const std::vector<CuTrack>& named)
{
    std::vector<TrackNow> all;
    for (void* track : arrange::allTracks(arrange::activeProject())) {
        const CuTrack handle = arrange::handleOf(track);
        const mi::Channel ch = soloChannel(mi::channelDeviceOfTrack(handle));
        all.push_back({ handle, arrange::kindOfTrack(arrange::eventOfObject(track)), ch.dev && soloOn(ch) });
    }
    return othersHeard(all, named);
}

std::vector<SoloWas> states(const Render& r)
{
    std::vector<SoloWas> was;
    for (const Channel& c : r.channels) was.push_back(c.was);
    return was;
}

void putBack(const Render& r)
{
    if (!r.touched) return;
    if (!r.channels.empty()) press(r.channels, soloBack(states(r)));
    const Transport t;
    if (!t || !r.moved) return;
    auto moved = [](double a, double b) { return std::fabs(a - b) > 1e-6; };
    if (moved(t.left(), r.left) || moved(t.right(), r.right)) t.setLocators(r.left, r.right);
    if (t.cycle() != r.cycle) t.setCycle(r.cycle);
    if (moved(t.position(), r.position)) t.locate(r.position);
}

bool sameProject(const Render& r) { return arrange::activeProject() && model::projectSerial() == r.project; }

// What the render touched goes back, as long as its project is the active one. False: it is not.
bool restore(const Render& r)
{
    const bool same = sameProject(r);
    if (same) putBack(r);
    else if (!r.channels.empty()) CU_LOGW("cubays.exp.song: another project became active during a render, the solos of its own are not put back");
    return same;
}

// Why Cubase must not be asked to render now. It takes the project that is active then.
Outcome hindrance(const Render& r)
{
    if (!sameProject(r)) return { CU_SONG_PROJECT_CHANGED, "another project became active before the render" };
    return checkCalm();
}

void finish(const Render& r, bool answered, const Answer& answer, const std::string& text)
{
    Result out;
    out.mutedTracks = r.muted;
    out.others = r.others;
    const bool same = restore(r);
    std::error_code ec;
    const fs::path made = widen(answer.file);
    const bool there = fs::exists(made, ec);
    switch (const int status = renderStatus(same, answered, answer, there)) {
    case CU_SONG_PROJECT_CHANGED:
        out.outcome = { status, "another project became active during the render" };
        if (answered && answer.success && there) fs::remove(made, ec);
        break;
    case CU_SONG_FAILED:
        out.outcome = { status, "Cubase did not render: " + (text.empty() ? std::string("no answer") : text) };
        break;
    case CU_SONG_NOT_RENDERED:
        out.outcome = { status, "the render was cancelled, or Cubase could not write the file" };
        break;
    default:
        const DWORD error = moveRender(made, r.target);
        const bool moved = !error;
        out.file = moved ? narrow(r.target.wstring()) : answer.file;
        const bool readable = readAudioFile(out.file, out.audio);
        if (!moved) out.outcome = { CU_SONG_FILE, "the rendered file could not be moved (" + std::to_string(error) + ")" };
        else if (!readable) out.outcome = { CU_SONG_FAILED, "the rendered file cannot be read" };
    }
    endWork(std::move(out));
}

void giveUp(const Render& r, Outcome why)
{
    resumeInput();
    restore(r);
    Result out;
    out.mutedTracks = r.muted;
    out.outcome = std::move(why);
    endWork(std::move(out));
}

// The output a render takes, NULL: the exporter cannot be used here.
void* exportedOutput()
{
    static const bool known = [] { std::string why; return mixdown::resolveHost(why); }();
    if (!known || mixdown::g_faulted) return nullptr;
    std::vector<void*> outputs;
    mi::outputChannels(outputs);
    return !outputs.empty() && mixdown::widthOf(outputs.front(), CU_MIXDOWN_CHANNEL_SETTINGS) > 0 ? outputs.front() : nullptr;
}

// Cubase's exporter, from its beginning to its end. As a task of its own: timers and tasks go on inside.
void exportNow(const Render& r)
{
    std::error_code ec;
    const fs::path folder = fs::temp_directory_path(ec) / (L"cubays-render-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    fs::create_directory(folder, ec);
    Answer answer;
    std::string text = "nothing can be written in " + narrow(folder.wstring());
    bool ran = false;
    if (!ec) {
        mixdown::Made made;
        ran = arrange::guarded([&] {
            void* const output = sameProject(r) ? exportedOutput() : nullptr;
            if (!output) return;
            mixdown::Order order{ { output }, folder.wstring(), CU_MIXDOWN_CHANNEL_SETTINGS, 24, projectRate(arrange::activeProject()), r.start, r.start + r.seconds };
            order.waits = true;                                      // solos were pressed just before it
            made = mixdown::run(order, {});
        });
        if (!ran) mixdown::g_faulted = true;
        text = made.text;
        // As the request answers a cancel: it came to its end, and there is no file.
        if (made.done || made.cancelled) answer = { true, made.files.empty() ? narrow((folder / L"none").wstring()) : narrow(made.files.front()) };
    }
    resumeInput();
    finish(r, ran, answer, ran ? text : "Cubase had an error in the export");
    dropFolder(folder, widen(answer.file));
}

void send(const std::shared_ptr<Render>& r)
{
    // Cubase was free for a while since `begin`: the user may have switched the project or begun to record.
    if (Outcome o = hindrance(*r); !o.ok()) return giveUp(*r, std::move(o));
    // Read this late: right after a stop, or after the cycle was switched, the cursor is not where it will be.
    const Transport t;
    if (t) {
        r->position = t.position();
        r->left = t.left();
        r->right = t.right();
        r->cycle = t.cycle();
        r->moved = true;
    }
    if (!r->tracks.empty()) r->others = soloedBeside(r->tracks);
    bool exports = false;
    arrange::guarded([&] { exports = exportedOutput() != nullptr; });
    if (exports) return postToUi([r] { exportNow(*r); });
    if (!request(renderRequest(r->start, r->seconds), [r](bool ok, const std::string& text) { finish(*r, ok, readAnswer(text), text); })) finish(*r, false, {}, {});
}

// `due`: not before it. A mod can switch an EQ on until the request goes out.
void sendWhenReady(const std::shared_ptr<Render>& r, ULONGLONG due)
{
    auto ticker = std::make_shared<int>(0);
    *ticker = addTicker([r, ticker, due] {
        // Cubase stops playing a moment after it was told to.
        const ULONGLONG now = GetTickCount64();
        const Transport transport;
        if (now < due || (now < due + kStopMs && transport && transport.playing()) || plugins_internal::eq_wake::waiting()) return;
        removeTicker(*ticker);
        whenQuiet([r](bool quiet) {
            if (!quiet) return giveUp(*r, inHandOutcome());
            if (!plugins_internal::eq_wake::waiting()) return send(r);
            resumeInput();
            sendWhenReady(r, GetTickCount64());
        });
    }, "render");
}

// First task after the call: the state is read here, right before it is changed.
void begin(const std::shared_ptr<Render>& r)
{
    if (Outcome o = hindrance(*r); !o.ok()) return giveUp(*r, std::move(o));
    std::vector<void*> wanted;
    if (!r->tracks.empty())
        if (Outcome o = lookAtTracks(r->tracks, wanted, r->muted); !o.ok()) return giveUp(*r, std::move(o));
    const Transport t;
    if (!t) return giveUp(*r, { CU_SONG_FAILED, "no transport" });

    r->touched = true;
    if (t.playing()) t.stop();
    if (!wanted.empty()) {
        std::vector<void*> all;
        mi::audioChannels(all);
        for (void* device : all)
            if (const mi::Channel ch = soloChannel(device); ch.dev)
                r->channels.push_back({ device, { soloOn(ch), std::find(wanted.begin(), wanted.end(), device) != wanted.end() } });
        press(r->channels, soloForRender(states(*r)));
    }
    sendWhenReady(r, GetTickCount64() + kSettleMs);
}

// Where the file goes; empty: not a path a file can be made at.
fs::path targetOf(const char* utf8)
{
    std::error_code ec;
    if (!utf8) {
        const fs::path folder = rendersFolder();
        fs::create_directories(folder, ec);
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[64];
        swprintf(name, 64, L"%04u%02u%02u-%02u%02u%02u-%03u.wav", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        return fs::is_directory(folder, ec) && !fs::exists(folder / name, ec) ? folder / name : fs::path();
    }
    std::string text;
    if (!absolutePath(utf8, text)) return {};
    const fs::path path = widen(text);
    std::wstring type = path.extension().wstring();
    for (wchar_t& c : type) c = static_cast<wchar_t>(towlower(c));
    return type == L".wav" && fs::is_directory(path.parent_path(), ec) && !fs::exists(path, ec) ? path : fs::path();
}

} // namespace

std::wstring rendersFolder() { return dataDir() + L"\\renders"; }

int render(const CuHost* self, const CuSongRender* what, CuSongDoneFn done, void* ctx, uint32_t* jobOut)
{
    if (jobOut) *jobOut = 0;
    std::string mod;
    CuSongRender spec{};
    if (!onUiThread() || !self || !liveHostId(self, mod) || !done || !abi::copyIn(what, sizeof(CuSongRender), spec)) return CU_SONG_BAD_ARG;
    if (spec.trackCount < 0 || spec.trackCount > kMaxTracks || (spec.trackCount && !spec.tracks)) return CU_SONG_BAD_ARG;
    if (working()) return CU_SONG_BUSY;
    if (const int no = requestStatus()) return no;

    auto r = std::make_shared<Render>();
    r->tracks.assign(spec.tracks, spec.tracks + spec.trackCount);
    int answer = CU_SONG_FAULT;
    arrange::guarded([&] {
        arrange::Project project;
        Outcome o = projectFor(mod, project);
        if (o.ok()) o = checkCalm();
        if (o.ok() && undo::groupOpenNow()) o.status = CU_SONG_BUSY;
        if (o.ok() && !rangeOk(spec.startPpq, spec.endPpq, arrange::projectEndPpq(project.iface))) o.status = CU_SONG_OUT_OF_RANGE;
        std::vector<void*> wanted;
        if (o.ok() && !r->tracks.empty()) o = lookAtTracks(r->tracks, wanted, r->muted);
        if (o.ok()) {
            r->project = project.id;
            r->start = secondsAt(project.iface, spec.startPpq);
            r->seconds = secondsAt(project.iface, spec.endPpq) - r->start;
        }
        answer = o.status;
    });
    if (answer != CU_SONG_OK) return answer;
    r->target = targetOf(spec.fileUtf8);
    if (r->target.empty()) return CU_SONG_FILE;
    if (!beginWork(self, done, ctx, jobOut)) return CU_SONG_BAD_ARG;
    postToUi([r] { begin(r); });
    return CU_SONG_OK;
}

} // namespace cucu::service::song
