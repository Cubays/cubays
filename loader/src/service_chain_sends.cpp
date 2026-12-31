// Core service "cubays.exp.chain": the sends and the output of a channel, and where they can go.
#include <cstring>
#include <string>
#include <vector>
#include "log.h"
#include "service_abi_logic.h"
#include "service_chain_api.h"

namespace cucu::service::chain_api {

using namespace chain::logic;
namespace ci = chain_internal;

void fill(const Dest& d, CuChainDest& out)
{
    out = {};
    out.kind = d.kind;
    out.bus = d.bus;
    out.channel = d.channel;
    abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, d.name);
}

namespace {

Dest destFrom(const CuChainDest& in)
{
    return { in.kind, in.bus, in.channel, std::string(in.nameUtf8, strnlen(in.nameUtf8, sizeof in.nameUtf8)) };
}

// CU_CHAIN_OK with a channel that has this send (number >= 0) or an output (-1).
int channelWith(CuDeviceId id, int32_t number, Channel& ch)
{
    if (int r = channelById(id, ch)) return r;
    if (number < -1) return CU_CHAIN_NO_SLOT;
    bool has = false;
    if (!guarded("sends", id, [&] { has = number < 0 ? ci::hasOutput(ch) : number < ci::sendCount(ch); })) return CU_CHAIN_UNKNOWN;
    return has ? CU_CHAIN_OK : CU_CHAIN_NO_SLOT;
}

// What the asked destination is now; below 0: refused.
int offered(CuDeviceId id, const Channel& ch, int32_t number, const CuChainDest& want, Dest& to)
{
    std::vector<Dest> all;
    if (!guarded("destinations", id, [&] { ci::destinations(ch, number, all); })) return CU_CHAIN_UNKNOWN;
    const int i = resolveDest(all, destFrom(want));
    if (i >= 0) to = all[i];
    return i;
}

struct Writes {
    const Channel&         ch;
    int32_t                number;      // -1: the output
    const CuChainSendEdit& want;
    SendValues             to;
    uint32_t               written = 0;
};

void readNow(const Channel& ch, int32_t number, SendValues& now)
{
    if (number < 0) now.dest = ci::readOutput(ch);
    else ci::readSend(ch, number, now);
}

// The destination first: "No Bus" switches the send off, and a destination leaves the switch as it is.
void writeAll(void* ctx)
{
    Writes& w = *static_cast<Writes*>(ctx);
    for (uint32_t part : { CU_CHAIN_DESTINATION, CU_CHAIN_LEVEL, CU_CHAIN_PRE, CU_CHAIN_ON }) {
        if (!(w.want.which & part)) continue;
        SendValues now;
        readNow(w.ch, w.number, now);
        if (!(differing(w.want, w.to.dest, now) & part)) continue;
        w.written |= part;
        if (w.number < 0) ci::writeOutput(w.ch, w.to.dest);
        else ci::writeSend(w.ch, w.number, part, w.to);
    }
}

// Checks and writes the asked values of send `number`, or of the output with -1.
int setValues(const CuHost* self, const std::string& owner, CuDeviceId id, int32_t number, const CuChainSendEdit& want, CuChainResult& res)
{
    Channel ch;
    if (int r = channelWith(id, number, ch)) return r;
    SendFacts f;
    SendValues to;
    f.open = freeNow();
    if (!f.open && (want.which & CU_CHAIN_DESTINATION) && want.destination) {   // the menu is only made when none is open
        f.dest = offered(id, ch, number, *want.destination, to.dest);
        f.ready = ready();
    }
    const bool facts = guarded("send", id, [&] {
        SendValues now;
        readNow(ch, number, now);
        f.hasDest = now.dest.kind != CU_CHAIN_DEST_NONE;
        if (number < 0) f.busy = ci::outputBusy(ch) ? CU_CHAIN_DESTINATION : 0u;
        else { f.maxDb = ci::sendTopDb(ch, number); f.busy = ci::sendBusy(ch, number); }
    });
    if (!facts) return CU_CHAIN_UNKNOWN;
    if (int r = checkSend(want, f, res.refused)) return r;
    if (int r = entryFree(self, owner)) return r;
    if (want.flags & CU_CHAIN_CHECK_ONLY) return CU_CHAIN_OK;

    to.levelDb = want.levelDb;
    to.pre = want.pre;
    to.on = want.on;
    Writes w{ ch, number, want, to };
    beginEntry(self, owner);
    change(writeAll, &w, /*loading=*/false);
    res.written = w.written;
    if (w.written) res.history = endEntry(self, owner, /*plugin=*/false);
    SendValues now;
    const bool ok = guarded("read", id, [&] { readNow(ch, number, now); });
    if (ok) res.differs = differing(want, to.dest, now);
    CU_LOGD("chain: %s wrote %s %d of channel %llu: asked 0x%x, written 0x%x, differs 0x%x", owner.c_str(),
            number < 0 ? "output" : "send", number, (unsigned long long)id, want.which, res.written, res.differs);
    return !ok ? (w.written ? CU_CHAIN_CANNOT_TELL : CU_CHAIN_UNKNOWN) : res.differs ? CU_CHAIN_NOT_HELD : CU_CHAIN_OK;
}

} // namespace

int sendCount(CuDeviceId id)
{
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    int32_t n = 0;
    return guarded("sends", id, [&] { n = ci::sendCount(ch); }) ? n : CU_CHAIN_UNKNOWN;
}

int send(CuDeviceId id, int32_t number, CuChainSend* out)
{
    if (!abi::sizeOk(out, kSendV1) || number < 0) return CU_CHAIN_BAD_ARG;
    Channel ch;
    if (int r = channelWith(id, number, ch)) return r;
    CuChainSend s{};
    SendValues v;
    std::string level;
    if (!guarded("send", id, [&] { ci::readSend(ch, number, v, &level); s.maxDb = ci::sendTopDb(ch, number); })) return CU_CHAIN_UNKNOWN;
    s.number = number;
    s.on = v.on;
    s.pre = v.pre;
    s.levelDb = v.levelDb;
    abi::copyUtf8Z(s.levelUtf8, sizeof s.levelUtf8, level);
    fill(v.dest, s.destination);
    abi::copyOut(out, s);
    return CU_CHAIN_OK;
}

int setSend(const CuHost* self, CuDeviceId id, int32_t number, const CuChainSendEdit* wantIn, CuChainResult* out)
{
    CuChainSendEdit want{};
    std::string owner;
    if (!onUiThread() || number < 0 || !abi::copyIn(wantIn, kSendEditV1, want) || (out && !abi::sizeOk(out, kResultV1)) ||
        !liveHostId(self, owner))
        return CU_CHAIN_BAD_ARG;
    CuChainResult res{};
    const int status = setValues(self, owner, id, number, want, res);
    if (out) abi::copyOut(out, res);
    return status;
}

int output(CuDeviceId id, CuChainDest* out)
{
    if (!out) return CU_CHAIN_BAD_ARG;
    Channel ch;
    if (int r = channelWith(id, -1, ch)) return r;
    Dest d;
    if (!guarded("output", id, [&] { d = ci::readOutput(ch); })) return CU_CHAIN_UNKNOWN;
    fill(d, *out);
    return CU_CHAIN_OK;
}

int setOutput(const CuHost* self, CuDeviceId id, const CuChainDest* wantDest, uint32_t flags, CuChainResult* out)
{
    std::string owner;
    if (!onUiThread() || !wantDest || (out && !abi::sizeOk(out, kResultV1)) || !liveHostId(self, owner)) return CU_CHAIN_BAD_ARG;
    CuChainSendEdit want{};
    want.which = CU_CHAIN_DESTINATION;
    want.destination = wantDest;
    want.flags = flags;
    CuChainResult res{};
    const int status = setValues(self, owner, id, -1, want, res);
    if (out) abi::copyOut(out, res);
    return status;
}

int destinations(CuDeviceId id, int32_t number, CuChainDest* out, int cap)
{
    Channel ch;
    if (int r = channelWith(id, number, ch)) return r;
    if (listOpen()) return CU_CHAIN_BUSY;   // asking makes the value's menu anew, and the open one can be this
    std::vector<Dest> all;
    if (!guarded("destinations", id, [&] { ci::destinations(ch, number, all); })) return CU_CHAIN_UNKNOWN;
    for (size_t i = 0; out && i < all.size() && static_cast<int>(i) < cap; ++i) fill(all[i], out[i]);
    return static_cast<int>(all.size());
}

} // namespace cucu::service::chain_api
