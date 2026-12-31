// cubays.exp.song: the one import or render that runs at a time, and how its outcome reaches the mod.
#include <windows.h>
#include <filesystem>
#include <fstream>
#include "log.h"
#include "runtime.h"
#include "service_song_internal.h"
#include "service_song_logic.h"
#include "undo_logic.h"

namespace cucu {
int hostTableOwner(const CuHost* self, std::string* id, HMODULE* module);   // api.cpp
} // namespace cucu

namespace cucu::service::song {

namespace {

Work g_work;
uint32_t g_last = 0;
bool g_occupied = false;

} // namespace

bool working(uint32_t* id)
{
    if (id) *id = g_work.id;
    return g_work.id != 0 || g_occupied;
}

void occupy(bool on) { g_occupied = on; }

bool beginWork(const CuHost* self, CuSongDoneFn done, void* ctx, uint32_t* idOut)
{
    Work w;
    HMODULE module = nullptr;
    if (!done || hostTableOwner(self, &w.mod, &module) <= 0) return false;
    w.module = module;
    if (++g_last == 0) ++g_last;
    w.id = g_last;
    w.done = done;
    w.ctx = ctx;
    g_work = std::move(w);
    if (idOut) *idOut = g_work.id;
    return true;
}

void forgetWorkOf(const std::string& mod) { forgetCallback(g_work, mod); }

void endWork(Result result)
{
    const Work w = std::exchange(g_work, {});
    if (!w.id) return;
    if (!result.outcome.ok()) CU_LOGI("[%s] song: work %u ended with %d: %s", w.mod.c_str(), w.id, result.outcome.status, result.outcome.text.c_str());
    if (!w.done) return;
    // Dropped by the core when the mod is unloaded before it runs.
    postToUi([w, r = std::move(result)] {
        CuSongResult out{};
        out.structSize = sizeof out;
        out.status = r.outcome.status;
        out.job = w.id;
        out.mutedTracks = r.mutedTracks;
        out.track = r.track;
        out.seconds = r.audio.seconds();
        out.frames = r.audio.frames;
        out.sampleRate = r.audio.rate;
        out.channels = r.audio.channels;
        out.bits = r.audio.bits;
        out.fileUtf8 = r.file.c_str();
        out.textUtf8 = r.outcome.text.c_str();
        out.otherTracks = static_cast<int32_t>(r.others.size());
        out.others = r.others.empty() ? nullptr : r.others.data();
        w.done(w.ctx, &out);
    }, static_cast<HMODULE>(w.module));
}

bool readAudioFile(const std::string& utf8Path, AudioInfo& out)
{
    std::error_code ec;
    const std::filesystem::path path(widen(utf8Path));
    const uint64_t size = std::filesystem::file_size(path, ec);
    std::ifstream file(path, std::ios::binary);
    if (ec || !file) return false;
    return readAudioHeader([&](uint64_t at, uint8_t* to, size_t bytes) {
        file.clear();
        file.seekg(static_cast<std::streamoff>(at));
        return static_cast<bool>(file.read(reinterpret_cast<char*>(to), static_cast<std::streamsize>(bytes)));
    }, size, out);
}

bool absolutePath(const char* utf8, std::string& out)
{
    std::u16string wide;
    if (!utf8 || !undologic::utf8ToUtf16(utf8, 4096, wide)) return false;
    if (!std::filesystem::path(wide).is_absolute()) return false;
    out = utf8;
    return true;
}

} // namespace cucu::service::song
