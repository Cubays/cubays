// The calls into Cubase of cubays.exp.song. Which interfaces, and that an audio file and a render go through the requests of
// Cubase's project plug-in, follows johannhartmann/cubase-mcp (Apache-2.0), read as documentation; every slot, argument and
// ownership rule was read in Cubase's code (16.0.10.208) and in its own project plug-in, which calls most of them.
#include <windows.h>
#include <atomic>
#include <cstring>
#include <memory>
#include <utility>
#include <cubays/service_song.h>
#include <pluginterfaces/base/funknown.h>
#include "cubase.h"
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_checks.h"
#include "service_song_host.h"
#include "service_song_logic.h"
#include "symbols.h"

namespace cucu::service::song {

namespace {

constexpr GUID kTransport       { 0x7E64890C, 0xFA5C, 0x4ECB, { 0xB3, 0x7A, 0xD8, 0x06, 0x65, 0xA8, 0x6C, 0x99 } };   // class and interface
constexpr GUID kProjectPluginHost { 0x575879F1, 0xB270, 0x48BF, { 0x82, 0x1D, 0xBE, 0x11, 0x9C, 0xD3, 0x83, 0x5F } };

struct Slots {
    int32_t start, stop, isPlaying, position, setPosition, setLocators, left, right, setCycle, isCycle;
    int32_t setFixed, request;
} S;

#define TRANSPORT ".?AVTransportDevice@Transport@Steinberg@@", 0x2C0
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::start,        "ITransport.vslot.start",             TRANSPORT, "TransportDevice::start" },
    { &Slots::stop,         "ITransport.vslot.stop",              TRANSPORT, "TransportDevice::stop" },
    { &Slots::isPlaying,    "ITransport.vslot.isPlaying",         TRANSPORT, "TransportDevice::isPlaying" },
    { &Slots::setPosition,  "ITransport.vslot.setPosition",       TRANSPORT, "TransportDevice::setPosition" },
    { &Slots::position,     "ITransport.vslot.getCursor",         TRANSPORT, "TransportDevice::getCursor" },
    { &Slots::setLocators,  "ITransport.vslot.setLocators",       TRANSPORT, "TransportDevice::setLocators" },
    { &Slots::left,         "ITransport.vslot.getLeftLocator",    TRANSPORT, "TransportDevice::getLeftLocator" },
    { &Slots::right,        "ITransport.vslot.getRightLocator",   TRANSPORT, "TransportDevice::getRightLocator" },
    { &Slots::setCycle,     "ITransport.vslot.setCycle",          TRANSPORT, "TransportDevice::setCycle" },
    { &Slots::isCycle,      "ITransport.vslot.isCycle",           TRANSPORT, "TransportDevice::isCycle" },
    { &Slots::setFixed,     "MTempoTrackEvent.vslot.setFixedTempo", ".?AVMTempoTrackEvent@Steinberg@@", 0, "MTempoTrackEvent::setFixedTempo" },
    { &Slots::request,      "IProjectPluginHost.vslot.request",   ".?AVProjectPluginHost@Steinberg@@", 0x10, "ProjectPluginHost::request" },
};
#undef TRANSPORT

bool done(int32_t result) { return result == Steinberg::kResultOk; }

Queue g_queue;

// What Cubase calls while it works on a request (its IProjectPluginRequestCallback). Cubase holds a reference until its
// task is gone, also when it drops the request without a word (but see Lost); it calls on the UI thread, inside its own
// frames, so the answer goes on as a task of ours.
class Callback {
public:
    explicit Callback(std::shared_ptr<Reply> reply) : reply_(std::move(reply)) {}
    virtual int32_t queryInterface(const void* iid, void** out)
    {
        static constexpr GUID kUnknown{ 0, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
        if (!out) return Steinberg::kInvalidArgument;
        *out = nullptr;
        if (!iid || memcmp(iid, &kUnknown, sizeof kUnknown) != 0) return Steinberg::kNoInterface;
        addRef();
        *out = this;
        return Steinberg::kResultOk;
    }
    virtual uint32_t addRef() { return ++refs_; }
    virtual uint32_t release()
    {
        const uint32_t left = --refs_;
        if (!left) delete this;
        return left;
    }
    virtual void started(uint64_t) {}
    virtual void finished(uint64_t, const char* const* json) { end(true, json && *json ? *json : ""); }
    virtual void failed(uint64_t) { end(false, {}); }
protected:
    ~Callback() = default;                // only release deletes it
private:
    void end(bool ok, std::string answer)
    {
        g_queue.answered();
        resumeInput();
        if (!*reply_) return;             // too late: it was given up
        reply_->give(ok, std::move(answer));
    }
    std::atomic<uint32_t> refs_{ 1 };
    const std::shared_ptr<Reply> reply_;  // nobody else keeps it: with the callback goes the reply
};

// Until the answer is there: gives the request up when it is lost.
void watch(const std::shared_ptr<Reply>& reply)
{
    auto ticker = std::make_shared<int>(0);
    *ticker = addTicker([waiting = std::weak_ptr<Reply>(reply), ticker, lost = std::make_shared<Lost>(), project = model::projectSerial()] {
        const std::shared_ptr<Reply> r = waiting.lock();
        if (r && *r) {
            const bool same = arrange::activeProject() && model::projectSerial() == project;
            if (!(*lost)(same, dialogOpen() == 0, GetTickCount64())) return;
            CU_LOGW("cubays.exp.song: another project became active and Cubase never answered a request, it is given up. Save and restart Cubase before you import or export: its own export can crash now");
            g_queue.dropped();
            r->give(false, {});
        }
        removeTicker(*ticker);
    }, "song request");
}

} // namespace

bool resolveHost(std::string& why)
{
    std::vector<const char*> symbols;
    for (const auto& n : kNeeds) symbols.push_back(n.fn);
    if (!sym::allResolved(symbols.data(), symbols.size(), why)) { why = "missing symbols: " + why; return false; }
    if (!arrange::resolveHost(why) || !resolveSlots(S, kNeeds, why) || !resolveClips(why)) return false;
    if (!Transport()) { why = "Cubase's host classes have no transport"; return false; }
    if (!arrange::query(hostContext(), kProjectPluginHost)) { why = "Cubase's host context takes no requests"; return false; }
    return true;
}

// ------------------------------------------------------------------ transport
// One object for all; what we get is one more reference on it.
Transport::Transport() : it_(arrange::createInstance(kTransport)) {}
bool Transport::playing() const { return cb::vcall<uint8_t>(it_.p, S.isPlaying) != 0; }
bool Transport::cycle() const { return cb::vcall<uint8_t>(it_.p, S.isCycle) != 0; }
double Transport::position() const { return cb::vcall<double>(it_.p, S.position); }
double Transport::left() const { return cb::vcall<double>(it_.p, S.left); }
double Transport::right() const { return cb::vcall<double>(it_.p, S.right); }
void Transport::play() const { cb::vcall<uint8_t>(it_.p, S.start); }
void Transport::stop() const { cb::vcall<void>(it_.p, S.stop); }
void Transport::locate(double seconds) const { cb::vcall<void>(it_.p, S.setPosition, seconds); }
void Transport::setLocators(double left, double right) const { cb::vcall<void>(it_.p, S.setLocators, left, right); }
void Transport::setCycle(bool on) const { cb::vcall<void>(it_.p, S.setCycle, static_cast<uint8_t>(on)); }

// ------------------------------------------------------------------ fixed tempo
bool setFixedTempo(void* project, double bpm)
{
    const Ref track = arrange::projectObject(arrange::tempoTrackOf(project));
    return track && cb::vcall<uint8_t>(arrange::eventOfObject(track.p), S.setFixed, bpm) != 0;
}

// ------------------------------------------------------------------ requests
int requestStatus() { return g_queue.status(); }

bool request(const std::string& json, std::function<void(bool, const std::string&)> doneFn)
{
    const Ref host = arrange::query(hostContext(), kProjectPluginHost);
    if (!host) return false;
    auto reply = std::make_shared<Reply>(std::move(doneFn), [](std::function<void()> task) { postToUi(std::move(task)); });
    auto* callback = new Callback(reply);
    const char* text = json.c_str();
    uint64_t id = 0;                      // written always, so it must be there
    const int32_t sent = cb::vcall<int32_t>(host.p, S.request, &text, static_cast<void*>(callback), &id);
    if (done(sent)) watch(reply);
    else reply->cancel();
    callback->release();
    if (!done(sent)) CU_LOGE("cubays.exp.song: Cubase did not take a request (0x%x)", static_cast<unsigned>(sent));
    return done(sent);
}

} // namespace cucu::service::song
