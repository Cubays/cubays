// Offline selftest of the per-track model logic (tracks_logic.cpp). No Cubase. Exit code 0 = all passed.
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "tracks_logic.h"

using namespace cucu::tracks;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static bool diffIs(const std::vector<uintptr_t>& a, const std::vector<uintptr_t>& b, int added, int removed, int moved)
{
    ListDiff d = diffLists(a, b);
    return d.added == added && d.removed == removed && d.moved == moved;
}

int main()
{
    // Kinds: the event class decides, Group / FX / VCA by their channel; a switched-off one keeps the kind it had.
    {
        CHECK(classify("MAudioTrackEvent", "VSTAudioChannel") == Kind::Audio);
        CHECK(classify("MAudioTrackEvent", "") == Kind::Audio);                       // disabled audio track
        CHECK(classify("MInstrumentTrackEvent", "VstInstrumentChannel") == Kind::Instrument);
        CHECK(classify("MSamplerTrackEvent", "VstSamplerChannel") == Kind::Sampler);
        CHECK(classify("MDrumTrackEvent", "VstInstrumentChannel") == Kind::Drum);
        CHECK(classify("MMidiTrackEvent", "PMidiChannel") == Kind::Midi);
        CHECK(classify("MFolderTrack", "") == Kind::Folder);
        CHECK(classify("MDeviceTrackEvent", "VSTFxChannel") == Kind::Fx);
        CHECK(classify("MDeviceTrackEvent", "VSTGroupChannel") == Kind::Group);
        CHECK(classify("MDeviceTrackEvent", "VSTVCAChannel") == Kind::Vca);
        CHECK(classify("MDeviceTrackEvent", "", Kind::Group) == Kind::Group);
        CHECK(classify("MDeviceTrackEvent", "", Kind::Fx) == Kind::Fx);
        CHECK(classify("MDeviceTrackEvent", "", Kind::Audio) == Kind::Other);        // a kind another class gave does not stick
        CHECK(classify("MDeviceTrackEvent", "") == Kind::Other);
        CHECK(classify("MDeviceTrackEvent", "VSTOutputChannel", Kind::Fx) == Kind::Other);
        CHECK(classify("MMarkerTrackEvent", "") == Kind::Other);
        CHECK(classify("", "") == Kind::Other);
        CHECK(std::string(kindName(Kind::Fx)) == "fx" && std::string(kindName(Kind::Other)) == "other");
    }
    // Lanes: rows of the Track List that are no tracks.
    {
        CHECK(isLane("MAutomationTrackEvent") && isLane("MLaneTrackEvent"));
        for (const char* track : { "MAudioTrackEvent", "MInstrumentTrackEvent", "MMidiTrackEvent", "MDeviceTrackEvent", "MFolderTrack", "MTempoTrackEvent",
                                   "MSignatureTrackEvent", "MMarkerTrackEvent", "MChordTrackEvent", "MTrackEvent", "" })
            CHECK(!isLane(track));
    }
    // Life: listed wins; unlisted lives only on a live channel the track still holds; everything else is gone.
    {
        CHECK(lifeOf(true, true, true, true) == Life::Listed);
        CHECK(lifeOf(true, false, false, false) == Life::Listed);        // disabled, listed
        CHECK(lifeOf(true, true, false, false) == Life::Listed);         // channel just went, still listed: disabled
        CHECK(lifeOf(false, true, true, true) == Life::Unlisted);        // hidden / collapsed folder
        CHECK(lifeOf(false, true, false, true) == Life::Gone);           // deleted: channel kDestroyed
        CHECK(lifeOf(false, true, true, false) == Life::Gone);           // deleted, channel pinned elsewhere: track let go
        CHECK(lifeOf(false, false, false, false) == Life::Gone);         // disabled and unlisted: not provably alive
        CHECK(lifeOf(false, false, true, true) == Life::Gone);
    }
    // Info: selection alone is no change; a colour only counts while there is one.
    {
        Info a;
        a.name = "Audio 01"; a.color = 0xFF90A0B0; a.hasColor = true; a.enabled = true; a.hasInserts = true; a.kind = Kind::Audio;
        Info b = a;
        CHECK(!infoChanged(a, b));
        b.selected = true;
        CHECK(!infoChanged(a, b));
        b = a; b.name = "Bass";
        CHECK(infoChanged(a, b));
        b = a; b.color = 0xFFE53939;
        CHECK(infoChanged(a, b));
        b = a; b.enabled = false; b.hasInserts = false;
        CHECK(infoChanged(a, b));
        b = a; b.kind = Kind::Instrument;
        CHECK(infoChanged(a, b));
        Info c, d;
        c.color = 1; d.color = 2;                                        // no colour on either side: the value is noise
        CHECK(!infoChanged(c, d));
        d.hasColor = true;
        CHECK(infoChanged(c, d));
    }
    // List diffs.
    {
        CHECK(!diffLists({}, {}).any());
        CHECK(!diffLists({ 1, 2, 3 }, { 1, 2, 3 }).any());
        CHECK(diffIs({ 1, 2, 3 }, { 1, 2, 3, 4 }, 1, 0, 0));             // added at the end
        CHECK(diffIs({ 1, 2, 3 }, { 4, 1, 2, 3 }, 1, 0, 0));             // added at the top: nothing moved
        CHECK(diffIs({ 1, 2, 3 }, { 1, 3 }, 0, 1, 0));                   // deleted / hidden / collapsed
        CHECK(diffIs({ 1, 3 }, { 1, 2, 3 }, 1, 0, 0));                   // undo / shown / expanded
        CHECK(diffIs({ 1, 2, 3, 4 }, { 1, 3, 4, 2 }, 0, 0, 1));          // one track moved down
        CHECK(diffIs({ 1, 2, 3, 4 }, { 4, 1, 2, 3 }, 0, 0, 1));          // one track moved to the top
        CHECK(diffIs({ 1, 2, 3, 4 }, { 4, 3, 2, 1 }, 0, 0, 3));          // reversed
        CHECK(diffIs({ 1, 2, 3 }, { 3, 5, 1 }, 1, 1, 1));                // everything at once
        CHECK(diffIs({ 1, 2 }, {}, 0, 2, 0));                            // project closed
        CHECK(diffLists({ 1 }, { 2 }).any());
        std::vector<uintptr_t> big, bigMoved;
        for (uintptr_t i = 1; i <= 600; ++i) big.push_back(i);
        bigMoved = big;
        bigMoved.erase(bigMoved.begin() + 10);
        bigMoved.insert(bigMoved.begin() + 500, 11);
        CHECK(diffIs(big, bigMoved, 0, 0, 1));
    }
    // Watch counts: per mod, a track is watched while any mod holds it; a mod's unload drops only its own.
    {
        WatchCounts w;
        CHECK(w.empty() && !w.watched(7));
        CHECK(w.add(7, "rack") == 1);
        CHECK(w.add(7, "rack") == 2);
        CHECK(w.add(7, "probe") == 1);
        CHECK(w.add(9, "rack") == 1);
        CHECK(w.count(7, "rack") == 2 && w.count(7, "probe") == 1 && w.count(7, "other") == 0);
        CHECK(w.remove(7, "rack") == 1 && w.watched(7));
        CHECK(w.remove(7, "other") == -1);
        CHECK(w.remove(8, "rack") == -1);
        CHECK(w.remove(7, "probe") == 0 && w.watched(7));               // rack still holds one
        CHECK(w.remove(7, "probe") == -1);
        std::vector<uintptr_t> dropped = w.dropOwner("rack");
        CHECK(dropped.size() == 2 && !w.watched(7) && !w.watched(9) && w.empty());
        CHECK(w.add(9, "rack") == 1 && w.add(9, "probe") == 1);
        dropped = w.dropOwner("probe");
        CHECK(dropped.empty() && w.watched(9) && w.tracks().size() == 1);
        CHECK(w.remove(9, "rack") == 0 && !w.watched(9));
        w.add(3, "a");
        w.clear();
        CHECK(w.empty());
    }
    // Track QC change detection: an assignment or learn changes, values are not part of it.
    {
        QcState a, b;
        CHECK(!qcStateChanged(a, b));
        a.read = true;
        CHECK(qcStateChanged(a, b));                                    // reached / not reached
        b.read = true;
        b.dest[3] = 0x1000;
        CHECK(qcStateChanged(a, b));                                    // slot 4 assigned
        a.dest[3] = 0x1000;
        CHECK(!qcStateChanged(a, b));
        a.dest[3] = 0x2000;
        CHECK(qcStateChanged(a, b));                                    // another parameter
        a.dest[3] = 0x1000;
        a.learning = true;
        a.learnSlot = 2;
        CHECK(qcStateChanged(a, b));                                    // learn on
        b.learning = true;
        b.learnSlot = 2;
        CHECK(!qcStateChanged(a, b));
        b.learnSlot = 5;
        CHECK(qcStateChanged(a, b));                                    // learn moved to another slot
        a.learning = b.learning = false;
        CHECK(!qcStateChanged(a, b));                                   // the slot does not count while learn is off
        b.dest[7] = 1;
        CHECK(qcStateChanged(a, b));                                    // the last slot counts
    }
    // Track QC values: 0..1 on Cubase's integer scale (0..32767 for a continuous slot), clamped, rounded.
    {
        CHECK(qcToInt(0.0, 0, 32767) == 0 && qcToInt(1.0, 0, 32767) == 32767);
        CHECK(qcToInt(0.5, 0, 32767) == 16384);                         // seen live: setInt(16384) = 0.5000
        CHECK(qcToInt(0.3, 0, 32767) == 9830);                          // live: 0.3 -> 9830
        CHECK(qcToInt(-0.2, 0, 32767) == 0 && qcToInt(7.0, 0, 32767) == 32767);
        CHECK(qcToInt(std::nan(""), 0, 100) == 0);                     // NaN -> min
        CHECK(qcToInt(0.5, 0, 0) == 0 && qcToInt(0.5, 5, 3) == 5);      // no range
        CHECK(qcToInt(0.5, 0, 1) == 1 && qcToInt(0.49, 0, 1) == 0);     // toggle
        CHECK(qcToInt(0.5, -10, 10) == 0 && qcToInt(0.75, 0, 3) == 2);  // discrete
        CHECK(qcToNormalized(16384, 0, 32767) > 0.50001 && qcToNormalized(16384, 0, 32767) < 0.50003);
        CHECK(qcToNormalized(0, 0, 32767) == 0.0 && qcToNormalized(32767, 0, 32767) == 1.0);
        CHECK(qcToNormalized(-5, 0, 10) == 0.0 && qcToNormalized(50, 0, 10) == 1.0);
        CHECK(qcToNormalized(3, 3, 3) == 0.0);
        for (int v = 0; v <= 32767; v += 97) CHECK(qcToInt(qcToNormalized(v, 0, 32767), 0, 32767) == v);   // round trip
    }
    // The Inspector's QC header values: a fixed list of names, each readable and / or writable.
    {
        CHECK(qcHeaderCheck("QCReadAll", false, 0) == QcHeaderVerdict::Ok);
        CHECK(qcHeaderCheck("QCReadAll", true, 1) == QcHeaderVerdict::Ok && qcHeaderCheck("QCReadAll", true, 0) == QcHeaderVerdict::Ok);
        CHECK(qcHeaderCheck("QCWriteAll", true, 1) == QcHeaderVerdict::Ok && qcHeaderCheck("QCActive", true, 0) == QcHeaderVerdict::Ok);
        CHECK(qcHeaderCheck("QCActive", false, 0) == QcHeaderVerdict::Ok);
        CHECK(qcHeaderCheck("QCWriteAll", true, 2) == QcHeaderVerdict::BadValue && qcHeaderCheck("QCWriteAll", true, -1) == QcHeaderVerdict::BadValue);
        CHECK(qcHeaderCheck("resetToDefault", true, 1) == QcHeaderVerdict::Ok);
        CHECK(qcHeaderCheck("resetToDefault", true, 0) == QcHeaderVerdict::BadValue);      // only 1 triggers it
        CHECK(qcHeaderCheck("resetToDefault", false, 0) == QcHeaderVerdict::WriteOnly);
        CHECK(qcHeaderCheck("active", false, 0) == QcHeaderVerdict::Ok && qcHeaderCheck("active", true, 1) == QcHeaderVerdict::ReadOnly);
        CHECK(qcHeaderCheck("supportSetDefaultFactoryQC", false, 0) == QcHeaderVerdict::Ok);
        CHECK(qcHeaderCheck("supportSetDefaultFactoryQC", true, 1) == QcHeaderVerdict::ReadOnly);
        CHECK(qcHeaderCheck("QCLearn", false, 0) == QcHeaderVerdict::UnknownName);          // trackQcLearn's
        CHECK(qcHeaderCheck("removeAll", true, 1) == QcHeaderVerdict::UnknownName);         // trackQcClear's
        CHECK(qcHeaderCheck("setDefaultFactoryQC", true, 1) == QcHeaderVerdict::UnknownName);
        CHECK(qcHeaderCheck("qcreadall", false, 0) == QcHeaderVerdict::UnknownName);        // exact match
        CHECK(qcHeaderCheck("", true, 1) == QcHeaderVerdict::UnknownName && qcHeaderCheck(nullptr, false, 0) == QcHeaderVerdict::UnknownName);
    }
    // Track QC learn sessions: Cubase's learn on a channel goes off when the last mod's session on it ends.
    {
        QcLearns l;
        CHECK(l.empty() && !l.on(100));
        l.start(1, 100, "rack");
        l.start(1, 100, "probe");
        l.start(2, 200, "rack");
        CHECK(l.size() == 3 && l.on(100) && l.on(200));
        std::vector<uintptr_t> off = l.dropOwner("rack");
        CHECK(off.size() == 1 && off[0] == 200);                        // probe still learns on 100
        CHECK(l.on(100) && !l.on(200));
        off = l.dropOwner("rack");
        CHECK(off.empty());
        l.start(1, 100, "probe");                                       // again: still one session
        CHECK(l.size() == 1);
        l.start(1, 101, "probe");                                       // the track's channel now (re-created)
        CHECK(l.size() == 1 && l.on(101) && !l.on(100));
        CHECK(l.dropChannel(101) == 1 && l.empty());                    // learn went off in Cubase: nothing to switch
        CHECK(l.dropChannel(101) == 0);
        l.start(1, 100, "rack");
        l.start(1, 100, "probe");
        l.start(3, 300, "rack");
        l.start(4, 400, "rack");
        // track 1 no longer holds channel 100 (unwatched, switched off): both sessions end, 100 is switched off once
        off = l.prune([](uintptr_t t, uintptr_t c) { return !(t == 1 && c == 100); });
        CHECK(off.size() == 1 && off[0] == 100 && l.size() == 2);
        off = l.prune([](uintptr_t, uintptr_t) { return true; });
        CHECK(off.empty() && l.size() == 2);
        off = l.prune([](uintptr_t t, uintptr_t) { return t != 4; });
        CHECK(off.size() == 1 && off[0] == 400 && l.on(300) && !l.on(400));
        l.clear();
        CHECK(l.empty());
    }

    std::printf("tracks selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
