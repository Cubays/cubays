// Offline selftest for core service "cubays.exp.sampler" v1 pure logic (service_sampler_logic.h): the controls and their limits, four
// numbers and the points of an envelope, the plug-in's saved state. No Cubase.
#include <cstdio>
#include <limits>
#include <set>
#include <string>
#include "service_sampler_logic.h"

using namespace cucu::service::sampler::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

const double kNan = std::numeric_limits<double>::quiet_NaN();

void testControls()
{
    std::set<int32_t> controls;
    std::set<uint32_t> params;
    for (const Control& c : kControls) {
        controls.insert(c.control);
        params.insert(c.param);
        CHECK(controlOf(c.control) == &c && c.unit >= CU_SAMPLER_KEY && c.unit <= CU_SAMPLER_HZ && *c.title);
    }
    CHECK(controls.size() == std::size(kControls) && params.size() == std::size(kControls));
    CHECK(*controls.begin() == CU_SAMPLER_ROOT_KEY && *controls.rbegin() == CU_SAMPLER_KEY_HIGH && int(controls.size()) == CU_SAMPLER_KEY_HIGH);
    CHECK(!controlOf(0) && !controlOf(CU_SAMPLER_KEY_HIGH + 1));

    const Control& root = *controlOf(CU_SAMPLER_ROOT_KEY);
    const Control& cutoff = *controlOf(CU_SAMPLER_FILTER_CUTOFF);
    CHECK(checkValue(root, { 0, 127 }, 60, 0).ok() && checkValue(root, { 0, 127 }, 127, 0).ok());
    CHECK(checkValue(root, { 0, 127 }, 60.5, 3).status == CU_ARR_BAD_ARG && checkValue(root, { 0, 127 }, 60.5, 3).item == 3);
    CHECK(checkValue(root, { 0, 127 }, 128, 0).status == CU_ARR_OUT_OF_RANGE && checkValue(root, { 0, 127 }, -1, 0).status == CU_ARR_OUT_OF_RANGE);
    CHECK(checkValue(cutoff, { 10, 22000 }, 440.5, 0).ok() && checkValue(cutoff, { 10, 22000 }, kNan, 0).status == CU_ARR_BAD_ARG);
    CHECK(tidy(6.9999999) == 7 && tidy(-0.0000001) == 0 && !std::signbit(tidy(-0.0000001)) && tidy(0.2000000030) == 0.2);
    CHECK(same(root, 60, 60) && !same(root, 61, 60) && same(cutoff, 500.3, 500) && !same(cutoff, 502, 500));
}

// What a new sound has: full at once, 0.25 s to a sustain that is full too, 0.2 s to silence.
Envelope fresh() { return { 2, { { 0, 0 }, { 0.25f, 1 }, { 0.2f, 1 }, { 0, 0 } } }; }

void testEnvelope()
{
    Adsr a = adsrOf(fresh());
    CHECK(a.exact && a.attack == 0 && a.decay == 0.25 && a.sustain == 1 && a.release == 0.2);
    for (const Adsr& w : { Adsr{ 0.4, 0.2, 0.25, 0.3 }, Adsr{ 0, 0, 0, 0 }, Adsr{ 30, 30, 1, 30 } }) {
        const Envelope e = envelopeOf(w);
        Envelope again;
        CHECK(e.points.size() == 4 && e.sustain == 2 && readEnvelope(writeEnvelope(e), again));
        a = adsrOf(again);
        CHECK(a.exact && a.attack == w.attack && a.decay == w.decay && a.sustain == w.sustain && a.release == w.release);
    }
    // one that was drawn: the nearest four numbers, and that it is one
    Envelope drawn{ 3, { { 0.1f, 0 }, { 0.1f, 0.5f }, { 0.3f, 1 }, { 0.2f, 0.5f }, { 0.4f, 0.25f }, { 0, 0 } } };
    a = adsrOf(drawn);
    CHECK(!a.exact && a.attack == 0.2 && a.decay == 0.3 && a.sustain == 0.5 && a.release == 0.6);
    Envelope bent = fresh();
    bent.points[1].curve = 0.5f;
    CHECK(!adsrOf(bent).exact);
    Envelope rising{ 1, { { 0.5f, 0 }, { 0.2f, 1 }, { 0, 0 } } };
    a = adsrOf(rising);
    CHECK(!a.exact && a.attack == 0.5 && a.decay == 0 && a.sustain == 1 && a.release == 0.2);

    CHECK(checkAdsr({ 0, 0, 0, 0 }).ok() && checkAdsr({ 30, 30, 1, 30 }).ok());
    CHECK(!checkAdsr({ -0.1, 0, 1, 0 }).ok() && !checkAdsr({ 0, 30.1, 1, 0 }).ok() && !checkAdsr({ 0, 0, 1.1, 0 }).ok() && !checkAdsr({ 0, 0, 1, kNan }).ok() && !checkAdsr({ 0, 0, kNan, 0 }).ok());

    Bytes blob = writeEnvelope(fresh());
    Envelope e;
    CHECK(blob.size() == 68 && readEnvelope(blob, e));
    blob.pop_back();
    CHECK(!readEnvelope(blob, e) && !readEnvelope({}, e));
    Envelope beyond = fresh();
    beyond.sustain = 4;
    CHECK(!readEnvelope(writeEnvelope(beyond), e));
    Envelope odd = fresh();
    odd.points[1].level = 7;
    CHECK(!readEnvelope(writeEnvelope(odd), e));
}

// ------------------------------------------------------------------ a state as the plug-in writes it
struct Writer {
    Bytes b;
    void raw(const void* p, size_t n) { const auto* c = static_cast<const uint8_t*>(p); b.insert(b.end(), c, c + n); }
    void u32(uint32_t v) { raw(&v, 4); }
    void u16(uint16_t v) { raw(&v, 2); }
    void name(const std::string& s) { u32(uint32_t(s.size() + 1)); raw(s.c_str(), s.size() + 1); }
    void list(const std::string& s, uint32_t n) { name(s); u16(2); u16(6); u32(n); }
    void text(const std::string& s, const std::string& v) { name(s); u16(8); name(v); }
    void shown(const std::string& s, const std::string& v) { name(s); u16(8); u32(uint32_t(v.size() + 4)); raw(v.c_str(), v.size() + 1); raw("\xEF\xBB\xBF", 3); }
    void blob(const std::string& s, const Bytes& v) { name(s); u16(2); u16(7); u32(uint32_t(v.size())); raw(v.data(), v.size()); }
    void integer(const std::string& s, int64_t v) { name(s); u16(1); raw(&v, 8); }
};
Bytes document(const Bytes& amp)
{
    Writer w;
    w.u32(1);
    w.list("SamplerTrackDoc", 2);
    w.list("params", 5);
    w.shown("2", "C  3");
    w.blob("3E8", { 'E', 0, ':', 0 });
    w.blob("3F2", amp);
    w.blob("3F3", writeEnvelope(fresh()));
    w.text("400", "0");
    w.integer("octaveRange", 5);
    return w.b;
}

void testState()
{
    const Bytes amp = writeEnvelope(envelopeOf({ 0.4, 0.2, 0.25, 0.3 }));
    Bytes doc = document(amp), blob;
    CHECK(envelopeIn(doc, blob) && blob == amp);
    CHECK(putEnvelope(doc, writeEnvelope(fresh())) && doc == document(writeEnvelope(fresh())));
    const Bytes longer = writeEnvelope({ 3, { { 0.1f, 0 }, { 0.1f, 0.5f }, { 0.3f, 1 }, { 0.2f, 0.5f }, { 0.4f, 0.25f }, { 0, 0 } } });
    CHECK(putEnvelope(doc, longer) && doc == document(longer) && envelopeIn(doc, blob) && blob == longer);
    CHECK(putEnvelope(doc, amp) && doc == document(amp));

    Place p;
    CHECK(!Document(doc).find("params", "3F9", p) && !Document(doc).find("other", "3F2", p) && !Document(doc).find("", "3F2", p));
    CHECK(Document(doc).find("params", "2", p) && p.text);
    // a control: the text Cubase shows with its mark, or a number
    const Control &root = *controlOf(CU_SAMPLER_ROOT_KEY), odd{ 1, CU_SAMPLER_HZ, 0x400, "" }, none{ 1, CU_SAMPLER_HZ, 0x999, "" }, points{ 1, CU_SAMPLER_HZ, 0x3F2, "" };
    const auto textAt = [&](const char* name) { Place t; return Document(doc).find("params", name, t) ? std::string(doc.begin() + t.at, doc.begin() + t.at + t.size) : std::string(); };
    CHECK(putControl(doc, root, 61, "C# 3") && textAt("2") == std::string("C# 3\0\xEF\xBB\xBF", 8));
    CHECK(putControl(doc, odd, 1234.5678, "1235") && textAt("400") == std::string("1234.57\0", 8));
    CHECK(envelopeIn(doc, blob) && blob == amp);
    CHECK(!putControl(doc, none, 1, "1") && !putControl(doc, points, 1, "1") && !putControl(doc, root, 61, ""));
    CHECK(putControl(doc, root, 60, "C  3") && putControl(doc, odd, 0, "0") && doc == document(amp));
    // cut off anywhere before the end of the value: never found, never read past the end
    for (size_t n = 0; n < doc.size(); ++n) {
        const Bytes part(doc.begin(), doc.begin() + n);
        if (Document(part).find("params", "3F2", p)) { CHECK(p.at + p.size <= n); }
    }
    ++g_run;
    // a kind of value nobody has seen
    Writer w;
    w.u32(1); w.list("SamplerTrackDoc", 2); w.name("new"); w.u16(9); w.u32(0); w.list("params", 1); w.blob("3F2", amp);
    CHECK(!envelopeIn(w.b, blob));
    // lists in lists in lists
    Writer deep;
    deep.u32(1);
    for (int i = 0; i < 50; ++i) deep.list("params", 1);
    deep.blob("3F2", amp);
    CHECK(!envelopeIn(deep.b, blob));

    // around it: 12 bytes, a length, what is deflated
    const Bytes head{ 0, 0, 0x40, 0x28, 3, 0, 0, 0x20, 0, 0, 0, 0x7F, 4, 0, 0, 0, 0x78, 0x5E, 1, 2 };
    size_t at = 0, length = 0;
    CHECK(deflatedPart(head, at, length) && at == 16 && length == 4);
    const Bytes other = stateWith(head, { 0x78, 0x9C, 9, 9, 9, 9 });
    CHECK(other.size() == 22 && std::equal(head.begin(), head.begin() + 12, other.begin()) && deflatedPart(other, at, length) && length == 6);
    Bytes wrong = head;
    wrong.push_back(0);
    CHECK(!deflatedPart(wrong, at, length) && !deflatedPart({}, at, length) && !deflatedPart(Bytes(16), at, length));

    // a state a mod keeps: only for the same plug-in in the same version
    const uint8_t ours[16] = { 1, 2, 3 }, another[16] = { 1, 2, 4 };
    const Bytes all = keep(ours, head);
    Bytes back, newer = head;
    CHECK(all.size() == kKeptHead + head.size() && kept(all.data(), all.size(), ours, head, back) && back == head && kept(all.data(), all.size(), ours, other, back));
    CHECK(!kept(all.data(), all.size(), another, head, back) && !kept(head.data(), head.size(), ours, head, back) && !kept(nullptr, 0, ours, head, back) && !kept(all.data(), all.size() - 1, ours, head, back));
    newer[4] = 4;
    CHECK(!kept(all.data(), all.size(), ours, newer, back) && !kept(all.data(), all.size(), ours, {}, back));
    Bytes later = all;
    later[4] = 2;
    CHECK(!kept(later.data(), later.size(), ours, head, back));

    CHECK(settleMs(480, 48000) == 100 && settleMs(4096, 44100) == 186 && settleMs(2048, 44100) == 100 && settleMs(1 << 20, 44100) == 1000);
    CHECK(lookMs(480, 48000) == 12 && lookMs(2048, 44100) == 49 && lookMs(2048, 48000) == 45 && lookMs(128, 48000) == 7 && lookMs(0, 0) == 7);
    CHECK(giveUpMs(480, 48000) == 400 && giveUpMs(2048, 44100) == 400 && giveUpMs(4096, 44100) == 760 && giveUpMs(1 << 20, 44100) == 2000 && giveUpMs(0, 0) == 400);
    CHECK(settleMs(0, 48000) == 100 && settleMs(-5, 48000) == 100 && settleMs(4096, 0) == 100 && settleMs(4096, std::nan("")) == 100);
}

// A plug-in that takes a new sound in with its next stretch of audio, asked again and again on the way.
void testArrival()
{
    const auto says = [](const std::u16string& path, const char* end, const char* cutoff) {
        Bytes p(path.size() * 2 + 2);
        std::memcpy(p.data(), path.data(), path.size() * 2);
        Writer w;
        w.u32(1); w.list("SamplerTrackDoc", 1); w.list("params", 3); w.blob("3E8", p); w.text("16", end); w.text("3E", cutoff);
        return w.b;
    };
    const std::u16string clap = u"D:\\Drums\\clap \u62cd.wav", kick = u"D:\\Drums\\kick.wav";
    const Bytes old = says(kick, "100", "500"), half = says(clap, "0", "500"), later = says(clap, "100", "500"), all = says(clap, "100", "22000");
    std::u16string path;
    CHECK(pathIn(all, path) && path == clap);
    Arrival a(clap);
    CHECK(!a.look(old) && !a.look(old));
    CHECK(!a.look(half) && !a.look(half) && !a.look(half));        // two alike in one long stretch say nothing
    CHECK(!a.look(later) && !a.look(all) && a.look(all));
    Arrival back(clap);
    CHECK(!back.look(all) && !back.look(half) && !back.look(all) && back.look(all));
    Arrival never(clap);
    CHECK(!never.look({}) && !never.look({}) && !never.look(says(u"", "100", "0")) && !never.look(says(clap, "1000", "0")) && !never.look(says(clap, "1000", "0")));
    // "Lock Parameter Settings": the other values stay, the end does not.
    Arrival locked(clap);
    CHECK(!locked.look(says(clap, "61.2346", "440")) && !locked.look(says(clap, "61.2346", "440")) && !locked.look(says(clap, "100", "440")) && locked.look(says(clap, "100", "440")));
    Arrival nothing(u"");
    CHECK(!nothing.look(says(u"", "100", "0")) && !nothing.look(says(u"", "100", "0")));
    // The path is the plug-in's own: with the caller's "/" the two would never be the same.
    Arrival given(u"D:/Drums/clap \u62cd.wav");
    CHECK(!given.look(all) && !given.look(all));
}

void testGiven()
{
    const int one = 0, two = 0;
    Given g;
    g.put(&one, 11, 1000, 100, { 1 });
    g.put(&two, 22, 1010, 100, { 2 });
    CHECK(g.size() == 2 && g.find(&one, 11, 1050) && *g.find(&one, 11, 1050) == Bytes{ 1 } && *g.find(&two, 22, 1050) == Bytes{ 2 });
    g.put(&one, 11, 1060, 100, { 3 });
    CHECK(g.size() == 2 && *g.find(&one, 11, 1100) == Bytes{ 3 } && *g.find(&two, 22, 1100) == Bytes{ 2 });
    CHECK(!g.find(&two, 22, 1110) && g.size() == 1 && g.find(&one, 11, 1110));
    CHECK(!g.find(&one, 33, 1110) && g.size() == 0 && !g.find(&one, 11, 1110));     // another plug-in in its place
    g.put(&one, 11, 2000, 100, { 4 });
    CHECK(!g.find(&one, 11, 2100) && g.size() == 0);
}

} // namespace

int main()
{
    testControls();
    testEnvelope();
    testState();
    testArrival();
    testGiven();
    std::printf("service_sampler selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
