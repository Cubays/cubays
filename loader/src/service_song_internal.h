#pragma once
// What the files of the core service cubays.exp.song share. service_song.cpp: the table, transport, tempo and signature;
// service_song_work.cpp: the one import or render that runs, and its callback; service_song_import.cpp and
// service_song_render.cpp: those two; service_song_host.cpp and service_song_clip.cpp: the calls into Cubase. UI thread.
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_song.h>
#include "service_song_audiofile.h"
#include "service_song_host.h"

namespace cucu::service::song {

// Why something is refused, or how it ended; CU_SONG_OK: it was not, it did.
struct Outcome {
    int status = CU_SONG_OK;
    std::string text;
    bool ok() const { return status == CU_SONG_OK; }
};

// The active project for a call of `mod`, and that nothing hinders a change of it now. Called inside arrange::guarded.
Outcome projectFor(const std::string& mod, arrange::Project& out);
Outcome checkCalm();                                            // recording, a dialog, undo or redo
double secondsAt(void* project, double ppq);
inline Outcome inHandOutcome() { return { CU_SONG_BUSY, "a mouse button or key is held down, or a menu or list is open" }; }   // whenQuiet

// ------------------------------------------------------------------ service_song_work.cpp
struct Result {
    Outcome     outcome;
    int         mutedTracks = 0;
    std::vector<CuTrack> others;
    CuTrack     track = nullptr;
    AudioInfo   audio;
    std::string file;
};
bool working(uint32_t* id = nullptr);                           // also while cubays.exp.mixdown has it occupied; id is 0 then
void occupy(bool on);
// Starts the work of `self`; until endWork, `working`. False: not a live table, or no callback.
bool beginWork(const CuHost* self, CuSongDoneFn done, void* ctx, uint32_t* idOut);
void forgetWorkOf(const std::string& mod);                      // the mod is unloaded: its work goes on without the callback
void endWork(Result result);                                    // the callback follows as a task of the mod
bool readAudioFile(const std::string& utf8Path, AudioInfo& out);
bool absolutePath(const char* utf8, std::string& out);          // valid UTF-8 and a full path

// ------------------------------------------------------------------ service_song_import.cpp, service_song_render.cpp
int importAudio(const CuHost* self, const CuSongImport* what, CuSongDoneFn done, void* ctx, uint32_t* jobOut);
std::wstring rendersFolder();                                   // where a render without a file name of its own goes
int render(const CuHost* self, const CuSongRender* what, CuSongDoneFn done, void* ctx, uint32_t* jobOut);

} // namespace cucu::service::song
