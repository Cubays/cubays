// Core service "cubays.exp.mixdown" v1 (sdk/include/cubays/service_mixdown.h): the function table and the one export there can be. What
// Cubase does in it: service_mixdown_host.cpp. Names and progress: service_mixdown_logic.h.
//
// Cubase writes into a new folder of ours inside the one that was asked for, and the files are moved from there under their own names when
// all of them are complete: no file of the user is touched before that, and a cancel or an error leaves nothing behind.
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <cubays/service_mixdown.h>
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_arrange_internal.h"
#include "service_logic.h"
#include "service_mixdown_host.h"
#include "service_mixdown_logic.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "service_song_internal.h"
#include "service_song_logic.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);                       // api.cpp
int hostTableOwner(const CuHost* self, std::string* id, HMODULE* module);      // api.cpp
} // namespace cucu

namespace cucu::service::mixdown {
namespace {

namespace fs = std::filesystem;

constexpr uint64_t kSettleMs = 150;       // Cubase hands some edits to its audio engine only on its next idle pass
constexpr uint64_t kRingOutMs = 1000;     // from the last sound to an export: as long as Cubase sleeps for it, see service_mixdown_host.cpp
constexpr uint64_t kLookMs = 50;
constexpr uint64_t kHandMs = 2000;        // the longest wait for a mouse button or key to be let go
constexpr size_t kLongestPath = 259;      // Cubase makes its files with the plain Windows calls

struct Work {
    uint32_t id = 0;
    std::string mod;
    HMODULE module = nullptr;
    CuMixdownDoneFn done = nullptr;       // null: nobody waits for it any more
    void* ctx = nullptr;

    uint64_t project = 0;
    std::vector<CuDeviceId> channels;
    std::vector<fs::path> targets;
    fs::path folder;
    bool replace = false;
    Order order;

    bool begun = false, cancelled = false;
    Progress progress;
};
std::shared_ptr<Work> g_work;             // the one that waits or runs
uint32_t g_last = 0;
bool g_stopped = false;
uint64_t g_sounded = 0;                   // when Cubase was last seen playing, rendering or exporting
std::map<std::string, std::string> g_refused;     // why the last `start` of a mod was, for `why`

struct Ended {
    int status = CU_MIXDOWN_OK;
    std::string text;
    std::vector<fs::path> files;
};

wchar_t foldCase(wchar_t c) { return static_cast<wchar_t>(reinterpret_cast<uintptr_t>(CharLowerW(reinterpret_cast<LPWSTR>(static_cast<uintptr_t>(c))))); }

int statusOf(const song::Outcome& o)
{
    switch (o.status) {
    case CU_SONG_OK: return CU_MIXDOWN_OK;
    case CU_SONG_NO_PROJECT: return CU_MIXDOWN_NO_PROJECT;
    case CU_SONG_RECORDING: return CU_MIXDOWN_RECORDING;
    default: return CU_MIXDOWN_BUSY;
    }
}

void end(const std::shared_ptr<Work>& w, Ended ended)
{
    if (g_work == w) g_work.reset();
    if (w->begun) g_sounded = clock();
    song::occupy(false);
    CU_LOGI("cubays.exp.mixdown: [%s] export %u ended with %d, %d file(s)%s%s", w->mod.c_str(), w->id, ended.status, (int)ended.files.size(),
            ended.text.empty() ? "" : ": ", ended.text.c_str());
    if (!w->done) return;
    // Dropped by the core when the mod is unloaded before it runs.
    postToUi([w, ended = std::move(ended)] {
        std::vector<std::string> names;
        for (const fs::path& f : ended.files) names.push_back(narrow(f.wstring()));
        std::vector<CuMixdownFile> files;
        for (size_t i = 0; i < names.size(); ++i) {
            song::AudioInfo info;
            song::readAudioFile(names[i], info);
            files.push_back({ w->channels[i], info.frames, info.rate, info.channels, info.bits, 0, names[i].c_str() });
        }
        CuMixdownResult r{};
        r.structSize = sizeof r;
        r.status = ended.status;
        r.job = w->id;
        r.fileCount = static_cast<int32_t>(files.size());
        r.files = files.empty() ? nullptr : files.data();
        r.textUtf8 = ended.text.c_str();
        w->done(w->ctx, &r);
    }, w->module);
}

// A folder that is new on the disk and goes with what is in it; its parent too, when that was made for it.
class Room {
public:
    explicit Room(const fs::path& folder, uint32_t id)
    {
        madeParent_ = CreateDirectoryW(folder.c_str(), nullptr) != 0;
        if (madeParent_) parent_ = folder;
        const fs::path path = folder / (L".cubays-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(id));
        if (CreateDirectoryW(path.c_str(), nullptr)) path_ = path;
    }
    ~Room()
    {
        std::error_code ec;
        if (!path_.empty()) fs::remove_all(path_, ec);
        if (madeParent_) RemoveDirectoryW(parent_.c_str());          // stays when a file has come into it
    }
    Room(const Room&) = delete;
    Room& operator=(const Room&) = delete;
    const fs::path& path() const { return path_; }                   // empty: it could not be made
private:
    fs::path path_, parent_;
    bool     madeParent_ = false;
};

// Whether a file of the user can make way. Asked for all of them before Cubase begins: otherwise it would come out only after the export,
// with the ones before it already replaced.
bool canReplace(const fs::path& file)
{
    const DWORD attributes = GetFileAttributesW(file.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return true;          // there is none
    if (attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY)) return false;
    const HANDLE h = CreateFileW(file.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}
int targetsFree(const Work& w, std::string& text)
{
    std::error_code ec;
    for (const fs::path& file : w.targets) {
        if (!w.replace && fs::exists(file, ec)) return text = narrow(file.wstring()) + " is there already", CU_MIXDOWN_EXISTS;
        if (w.replace && !canReplace(file)) return text = narrow(file.wstring()) + " is in use or write-protected", CU_MIXDOWN_LOCKED;
    }
    return CU_MIXDOWN_OK;
}

// Under their own names. False: one could not be moved, and `out` says why; those before it are there.
bool moveAll(const Work& w, const std::vector<std::wstring>& made, Ended& out)
{
    for (size_t i = 0; i < made.size(); ++i) {
        if (MoveFileExW(made[i].c_str(), w.targets[i].c_str(), w.replace ? MOVEFILE_REPLACE_EXISTING : 0)) {
            out.files.push_back(w.targets[i]);
            continue;
        }
        const DWORD error = GetLastError();
        out.status = error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS ? CU_MIXDOWN_EXISTS : CU_MIXDOWN_FOLDER;
        out.text = narrow(w.targets[i].wstring()) + " could not be written (" + std::to_string(error) + ")";
        return false;
    }
    return true;
}

// The channels are looked up again when it begins: one can have been deleted meanwhile.
int findChannels(const std::vector<CuDeviceId>& ids, int32_t effects, std::vector<Channel>& out, std::string& text)
{
    out.clear();
    for (CuDeviceId id : ids) {
        Channel ch;
        if (!findChannel(id, ch)) return CU_MIXDOWN_GONE;
        if (!ch.exports) return text = "Cubase does not export the channel \"" + ch.name + "\"", CU_MIXDOWN_WRONG_KIND;
        if (widthOf(ch.device, effects) <= 0) {
            text = "the channel \"" + ch.name + "\" has no audio channels where the export would take its sound: Cubase would never come back from it";
            return CU_MIXDOWN_NO_WIDTH;
        }
        out.push_back(std::move(ch));
    }
    return CU_MIXDOWN_OK;
}

// Why it cannot begin now.
int hindrance(const Work& w, std::string& text)
{
    if (w.cancelled || g_stopped) return CU_MIXDOWN_CANCELLED;
    arrange::Project project;
    if (const song::Outcome o = song::projectFor(w.mod, project); !o.ok()) return text = o.text, statusOf(o);
    if (project.id != w.project) return text = "another project became active before the export", CU_MIXDOWN_PROJECT_CHANGED;
    if (const song::Outcome o = song::checkCalm(); !o.ok()) return text = o.text, statusOf(o);
    return undo::groupOpenNow() ? CU_MIXDOWN_BUSY : CU_MIXDOWN_OK;
}

void exportNow(const std::shared_ptr<Work>& w)
{
    Ended ended;
    std::vector<Channel> channels;
    ended.status = CU_MIXDOWN_FAULT;
    arrange::guarded([&] {
        ended.status = hindrance(*w, ended.text);
        if (ended.status == CU_MIXDOWN_OK) ended.status = findChannels(w->channels, w->order.effects, channels, ended.text);
        if (ended.status == CU_MIXDOWN_OK) ended.status = targetsFree(*w, ended.text);
    });
    if (ended.status != CU_MIXDOWN_OK) return end(w, std::move(ended));
    {
        const Room room(w->folder, w->id);
        if (room.path().empty()) return end(w, { CU_MIXDOWN_FOLDER, "nothing can be written in " + narrow(w->folder.wstring()), {} });
        for (const Channel& ch : channels) w->order.channels.push_back(ch.device);
        w->order.folder = room.path().wstring();
        w->progress.begin(passesOf(w->order.effects, static_cast<int>(channels.size())));
        w->begun = true;
        CU_LOGI("cubays.exp.mixdown: [%s] exports %d channel(s), %.3f to %.3f s, %d bit, %.0f Hz, effects %d", w->mod.c_str(), (int)channels.size(),
                w->order.start, w->order.end, w->order.bits, w->order.rate, w->order.effects);
        const Told told{ [&](int32_t from, int32_t to) { w->progress.start(from, to); }, [&](int32_t second) { w->progress.at(second); } };
        Made made;
        if (!arrange::guarded([&] { made = run(w->order, told); })) {
            g_faulted = true;
            CU_LOGE("cubays.exp.mixdown: Cubase faulted in an export; no other one until it is started again");
            ended = { CU_MIXDOWN_FAULT, "Cubase had an error in the export. Where it still takes input, save under another name; then start it again", {} };
        }
        else if (made.done && made.files.size() == channels.size()) moveAll(*w, made.files, ended);
        else if (!made.done && made.cancelled && made.text.empty()) ended.status = CU_MIXDOWN_CANCELLED;
        else ended = { CU_MIXDOWN_FAILED, !made.text.empty() ? made.text : "Cubase did not make the files", {} };
    }
    end(w, std::move(ended));
}

// For as long as Cubase runs, from the first use of the service on: an export has to know how long it has been quiet before it was asked for.
void listenToCubase()
{
    static uint64_t next = 0;
    const uint64_t now = clock();
    if (g_stopped || now < next) return;
    next = now + kLookMs;
    arrange::guarded([&] { if ((g_work && g_work->begun) || (!g_work && song::working()) || playing()) g_sounded = now; });
}

// Not while something still rings out, and not in the middle of what the user does: a drag or an open menu would lose its end.
void whenFree(const std::shared_ptr<Work>& w)
{
    auto ticker = std::make_shared<int>(0);
    *ticker = addTicker([w, ticker, from = clock()] {
        const uint64_t now = clock();
        // When the user plays on after `start` stopped it, the exporter stops it, and he hears what he did in the file.
        const uint64_t free = std::max(from + kSettleMs, std::min(g_sounded, from + kSettleMs) + kRingOutMs);
        if (!w->cancelled && !g_stopped) {
            if (now < free || plugins_internal::eq_wake::waiting()) return;
            if (song::inHand()) {
                if (now < free + kHandMs) return;
                removeTicker(*ticker);
                return end(w, { CU_MIXDOWN_BUSY, song::inHandOutcome().text, {} });
            }
        }
        removeTicker(*ticker);
        postToUi([w] { exportNow(w); });
    }, "mixdown");
}

// ------------------------------------------------------------------ the table
bool wideOf(const char* utf8, std::wstring& out)
{
    std::u16string wide;
    if (!undologic::utf8ToUtf16(utf8, 4096, wide)) return false;
    out.assign(wide.begin(), wide.end());
    return true;
}

// The folder is there, or can be made at once.
bool folderOk(const fs::path& folder)
{
    std::error_code ec;
    if (!folder.is_absolute() || folder.wstring().size() + 40 > kLongestPath) return false;
    if (fs::exists(folder, ec)) return fs::is_directory(folder, ec);
    return fs::is_directory(folder.parent_path(), ec);
}

int prepare(const CuMixdownWant& want, Work& w, std::string& text)
{
    std::wstring folder;
    if (!optionsOk(want) || !want.folderUtf8 || !wideOf(want.folderUtf8, folder)) return CU_MIXDOWN_BAD_ARG;
    while (folder.size() > 3 && (folder.back() == L'\\' || folder.back() == L'/')) folder.pop_back();
    std::vector<Wish> wishes(static_cast<size_t>(want.channelCount));
    for (int32_t i = 0; i < want.channelCount; ++i) {
        const CuMixdownChannel& ch = want.channels[i];
        if (std::find(w.channels.begin(), w.channels.end(), ch.channel) != w.channels.end()) return text = "a channel is there twice", CU_MIXDOWN_BAD_ARG;
        if (ch.nameUtf8 && !wideOf(ch.nameUtf8, wishes[i].given)) return CU_MIXDOWN_BAD_ARG;
        if (ch.nameUtf8 && wishes[i].given.empty()) return CU_MIXDOWN_NAME;
        w.channels.push_back(ch.channel);
    }
    arrange::Project project;
    if (const song::Outcome o = song::projectFor(w.mod, project); !o.ok()) return text = o.text, statusOf(o);
    w.project = project.id;
    if (const int no = hindrance(w, text)) return no;
    if (!song::rangeOk(want.startPpq, want.endPpq, arrange::projectEndPpq(project.iface))) return CU_MIXDOWN_OUT_OF_RANGE;
    std::vector<Channel> channels;
    if (const int no = findChannels(w.channels, want.effects, channels, text)) return no;
    for (size_t i = 0; i < wishes.size(); ++i) wishes[i].channel = widen(channels[i].name);
    std::vector<std::wstring> names;
    if (!namesFor(wishes, names, &foldCase)) return CU_MIXDOWN_NAME;
    w.folder = folder;
    if (!folderOk(w.folder)) return text = "the folder is not there and cannot be made, or its path is too long", CU_MIXDOWN_FOLDER;
    w.replace = (want.flags & CU_MIXDOWN_REPLACE) != 0;
    for (const std::wstring& name : names) {
        w.targets.push_back(w.folder / (name + L".wav"));
        if (w.targets.back().wstring().size() > kLongestPath) return text = "the path of a file is too long", CU_MIXDOWN_FOLDER;
    }
    if (const int no = targetsFree(w, text)) return no;
    w.order.effects = want.effects;
    w.order.bits = want.bits;
    w.order.rate = want.sampleRate > 0 ? want.sampleRate : song::projectRate(project.iface);
    w.order.start = song::secondsAt(project.iface, want.startPpq);
    w.order.end = song::secondsAt(project.iface, want.endPpq) + want.tailSeconds;
    return w.order.rate > 0 ? CU_MIXDOWN_OK : CU_MIXDOWN_FAILED;
}

int svcStart(const CuHost* self, const CuMixdownWant* want, CuMixdownDoneFn done, void* ctx, uint32_t* jobOut)
{
    if (jobOut) *jobOut = 0;
    CuMixdownWant spec{};
    auto w = std::make_shared<Work>();
    if (!onUiThread() || !self || !done || hostTableOwner(self, &w->mod, &w->module) <= 0 || !abi::copyIn(want, sizeof(CuMixdownWant), spec)) return CU_MIXDOWN_BAD_ARG;
    std::string& text = g_refused[w->mod];
    text.clear();
    if (g_stopped || g_work || song::working()) return text = "an import, a render or an export runs", CU_MIXDOWN_BUSY;
    if (g_faulted) return text = "Cubase had an error in an export of this session", CU_MIXDOWN_FAULT;
    int answer = CU_MIXDOWN_FAULT;
    if (!arrange::guarded([&] {
        answer = prepare(spec, *w, text);
        if (answer != CU_MIXDOWN_OK || !playing()) return;
        g_sounded = clock();
        stopPlaying();
    })) CU_LOGE("cubays.exp.mixdown: Cubase faulted in start");
    if (answer != CU_MIXDOWN_OK) return answer;
    if (++g_last == 0) ++g_last;
    w->id = g_last;
    w->done = done;
    w->ctx = ctx;
    g_work = w;
    song::occupy(true);
    if (jobOut) *jobOut = w->id;
    whenFree(w);
    return CU_MIXDOWN_OK;
}

// The export of this mod with that number, or null.
Work* workOf(const CuHost* self, uint32_t job)
{
    std::string mod;
    return self && liveHostId(self, mod) && g_work && g_work->id == job && g_work->mod == mod ? g_work.get() : nullptr;
}

int svcState(const CuHost* self, uint32_t job, CuMixdownState* out)
{
    if (!onUiThread() || !abi::sizeOk(out, sizeof(CuMixdownState))) return CU_MIXDOWN_BAD_ARG;
    const Work* w = workOf(self, job);
    if (!w) return CU_MIXDOWN_GONE;
    abi::copyOut(out, CuMixdownState{ 0, w->begun ? 1 : 0, w->progress.part() });
    return CU_MIXDOWN_OK;
}

int svcCancel(const CuHost* self, uint32_t job)
{
    if (!onUiThread()) return CU_MIXDOWN_BAD_ARG;
    Work* w = workOf(self, job);
    if (!w) return CU_MIXDOWN_GONE;
    w->cancelled = true;
    if (w->begun) cancelRun();
    return CU_MIXDOWN_OK;
}

int svcWhy(const CuHost* self, char* buf, int cap)
{
    std::string mod;
    if (!onUiThread() || !self || !liveHostId(self, mod)) return CU_MIXDOWN_BAD_ARG;
    const auto at = g_refused.find(mod);
    return abi::textOut(at == g_refused.end() ? std::string() : at->second, buf, cap);
}

const CuMixdownApi kTable = { CU_MIXDOWN_API_VERSION, (uint32_t)sizeof(CuMixdownApi), 0, 0, svcStart, svcWhy, svcState, svcCancel };

const void* init(std::string& why)
{
    if (!song::resolveHost(why) || !mixer_internal::resolve(why) || !resolveHost(why)) return nullptr;
    addTicker(listenToCubase, "mixdown.quiet");
    return &kTable;
}

// The export goes on to its end and is cleaned up, but nobody is told.
void modGone(const std::string& mod, bool)
{
    g_refused.erase(mod);
    if (g_work && g_work->mod == mod) g_work->done = nullptr;
}
void stop() { g_stopped = true; }

} // namespace
} // namespace cucu::service::mixdown

namespace cucu::service {

extern const Desc kMixdownService = {
    CU_SVC_MIXDOWN_NAME, CU_MIXDOWN_API_VERSION, true, mixdown::init, mixdown::modGone, mixdown::stop, nullptr, nullptr,
};

} // namespace cucu::service
