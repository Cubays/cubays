// Core service "cubays.exp.chain": where a MIDI or instrument track plays. Cubase has these two values in none of its
// histories, so the caller keeps what they were.
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>
#include "log.h"
#include "service_abi_logic.h"
#include "service_chain_api.h"
#include "service_chain_midi_logic.h"

namespace cucu::service::chain_api {

using namespace chain::logic;
namespace ci = chain_internal;

namespace {

constexpr size_t kMidiOutV1 = offsetof(CuMidiOut, port) + sizeof(CuMidiPort);

void fill(const Port& p, CuMidiPort& out)
{
    out = {};
    out.id = p.id;
    abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, p.name);
}

// CU_CHAIN_OK with the channel of a track that plays MIDI.
int channelOf(CuTrack track, Channel& ch)
{
    if (!onUiThread() || !track) return CU_CHAIN_BAD_ARG;
    if (!cb::activeRoot()) return CU_CHAIN_OTHER_PROJECT;
    bool plays = false;
    const bool ok = guarded("track", 0, [&] {
        if (void* dev = mixer_internal::channelDeviceOfTrack(track)) ch = mixer_internal::channelOfDevice(dev);
        plays = ch.dev && ci::playsMidi(ch);
    });
    return !ok ? CU_CHAIN_UNKNOWN : !ch.dev ? CU_CHAIN_GONE : plays ? CU_CHAIN_OK : CU_CHAIN_NO_SLOT;
}

int read(const Channel& ch, CuMidiOut& out)
{
    out = {};
    int32_t channel = 0;
    Port port;
    bool read = false, fixed = false;
    if (!guarded("MIDI output", 0, [&] { read = ci::readMidiOut(ch, channel, port); fixed = ci::playsItsInstrument(ch); }) || !read) return CU_CHAIN_UNKNOWN;
    out.channel = midiChannelOf(channel);
    out.flags = fixed ? static_cast<uint32_t>(CU_MIDI_OUT_FIXED) : port.id ? 0u : static_cast<uint32_t>(CU_MIDI_OUT_NONE);
    if (!fixed) fill(port, out.port);
    return CU_CHAIN_OK;
}

// What the track offers; below 0: why it cannot be asked.
int offered(const Channel& ch, std::vector<Port>& ports)
{
    if (listOpen()) return CU_CHAIN_BUSY;
    bool read = false;
    return guarded("MIDI outputs", 0, [&] { read = ci::midiPorts(ch, ports); }) && read ? CU_CHAIN_OK : CU_CHAIN_UNKNOWN;
}

struct Job {
    const Channel& ch;
    bool           toPort, toChannel;
    uint32_t       port;
    int32_t        channel;
};

void write(void* ctx)
{
    const Job& j = *static_cast<const Job*>(ctx);
    if (j.toPort) ci::writeMidiPort(j.ch, j.port);
    if (j.toChannel) ci::writeMidiChannel(j.ch, cubaseMidiChannel(j.channel));
}

} // namespace

int midiOut(CuTrack track, CuMidiOut* out)
{
    if (!abi::sizeOk(out, kMidiOutV1)) return CU_CHAIN_BAD_ARG;
    Channel ch;
    CuMidiOut now{};
    if (int r = channelOf(track, ch)) return r;
    if (int r = read(ch, now)) return r;
    abi::copyOut(out, now);
    return CU_CHAIN_OK;
}

int midiPorts(CuTrack track, CuMidiPort* out, int cap)
{
    Channel ch;
    std::vector<Port> ports;
    if (int r = channelOf(track, ch)) return r;
    if (ci::playsItsInstrument(ch)) return 0;
    if (int r = offered(ch, ports)) return r;
    for (size_t i = 0; out && i < ports.size() && static_cast<int>(i) < cap; ++i) fill(ports[i], out[i]);
    return static_cast<int>(ports.size());
}

int setMidiOut(const CuHost* self, CuTrack track, const CuMidiPort* want, int32_t channel, uint32_t flags, CuMidiOut* out)
{
    std::string owner;
    if (!onUiThread() || (out && !abi::sizeOk(out, kMidiOutV1)) || !liveHostId(self, owner) || (!want && channel == CU_MIDI_LEAVE) ||
        (flags & ~static_cast<uint32_t>(CU_CHAIN_CHECK_ONLY)))
        return CU_CHAIN_BAD_ARG;
    Channel ch;
    CuMidiOut now{};
    int status = channelOf(track, ch);
    if (status == CU_CHAIN_OK) status = read(ch, now);
    Job j{ ch, false, false, 0, channel };
    if (status == CU_CHAIN_OK && channel != CU_MIDI_LEAVE && !midiChannelOk(channel)) status = CU_CHAIN_OUT_OF_RANGE;
    if (status == CU_CHAIN_OK && want && (now.flags & CU_MIDI_OUT_FIXED)) status = CU_CHAIN_WRONG_KIND;
    if (status == CU_CHAIN_OK) status = ready();
    // Then Cubase would write to every selected track.
    bool toAll = false;
    if (status == CU_CHAIN_OK) status = !guarded("held keys", 0, [&] { toAll = ci::writesToAllSelected(); }) ? CU_CHAIN_UNKNOWN : toAll ? CU_CHAIN_BUSY : CU_CHAIN_OK;
    if (status == CU_CHAIN_OK && want) {
        std::vector<Port> ports;
        status = offered(ch, ports);
        const int i = status ? status : resolvePort(ports, { want->id, std::string(want->nameUtf8, strnlen(want->nameUtf8, sizeof want->nameUtf8)) });
        if (i < 0) status = i;
        else j.port = ports[i].id;
    }
    if (status == CU_CHAIN_OK && !(flags & CU_CHAIN_CHECK_ONLY)) {
        j.toPort = want && j.port != now.port.id;
        j.toChannel = channel != CU_MIDI_LEAVE && channel != now.channel;
        if (j.toPort || j.toChannel) {
            change(write, &j, /*loading=*/false);
            status = read(ch, now) ? CU_CHAIN_CANNOT_TELL
                   : (want && now.port.id != j.port) || (channel != CU_MIDI_LEAVE && now.channel != channel) ? CU_CHAIN_NOT_HELD : CU_CHAIN_OK;
            CU_LOGI("chain: %s set the MIDI output of a track%s%s: %d", owner.c_str(), j.toPort ? ", port" : "", j.toChannel ? ", channel" : "", status);
        }
    }
    if (out) abi::copyOut(out, now);
    return status;
}

} // namespace cucu::service::chain_api
