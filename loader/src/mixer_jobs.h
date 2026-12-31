#pragma once
// The jobs Cubase keeps for the next Idle to write a change of a strip, an insert or an instrument into the MixConsole History. Each saves
// the channel as it is then, and faults when the channel has gone by that time: so they run before a track can go.
#include <string>

namespace cucu::mixer_jobs {

bool resolve(std::string& why);     // once, on the UI thread, before the first runWaiting()
// Runs what waits, as Cubase's Idle does. False: some of it still waits (Cubase is in the middle of such a change, or closing), try again in a
// later UI turn. True also where resolve() failed.
bool runWaiting();

} // namespace cucu::mixer_jobs
