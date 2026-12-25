// Offline selftest for where a MIDI track plays (service_chain_midi_logic.h): channel numbers, and which port is meant.
// No Cubase.
#include <cstdio>
#include <string>
#include <vector>
#include "service_chain_midi_logic.h"

using namespace cucu::service::chain::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testChannels()
{
    CHECK(midiChannelOf(-1) == CU_MIDI_ANY_CHANNEL && midiChannelOf(0) == 1 && midiChannelOf(15) == 16);
    for (int32_t c = CU_MIDI_ANY_CHANNEL; c <= 16; ++c) CHECK(midiChannelOk(c) && midiChannelOf(cubaseMidiChannel(c)) == c);
    CHECK(!midiChannelOk(-1) && !midiChannelOk(17));
}

static void testPorts()
{
    const std::string lang(300, 'x');
    const std::vector<Port> all{ { 0, "Not Connected" }, { 7, "Synth" }, { 9, "Synth" }, { 11, "Keys" }, { 12, lang } };
    CHECK(resolvePort(all, { 0, "" }) == 0);                              // not connected
    CHECK(resolvePort(all, { 11, "" }) == 3 && resolvePort(all, { 0, "Keys" }) == 3);
    CHECK(resolvePort(all, { 7, "Keys" }) == 3);                          // an id of another session: the name counts
    CHECK(resolvePort(all, { 9, "Synth" }) == 2 && resolvePort(all, { 7, "Synth" }) == 1);
    CHECK(resolvePort(all, { 0, "Synth" }) == CU_CHAIN_AMBIGUOUS && resolvePort(all, { 5, "Synth" }) == CU_CHAIN_AMBIGUOUS);
    CHECK(resolvePort(all, { 11, "Gone" }) == CU_CHAIN_NOT_ALLOWED && resolvePort(all, { 99, "" }) == CU_CHAIN_NOT_ALLOWED);
    CHECK(resolvePort(all, { 0, "Not Connected" }) == CU_CHAIN_NOT_ALLOWED);   // a word of Cubase's language, no port
    CHECK(resolvePort(all, { 0, cutPortName(lang) }) == 4 && cutPortName(lang).size() == sizeof(CuMidiPort::nameUtf8) - 1);
    CHECK(resolvePort({}, { 0, "" }) == CU_CHAIN_NOT_ALLOWED);
}

int main()
{
    testChannels();
    testPorts();
    std::printf("cubays.exp.chain midi selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
