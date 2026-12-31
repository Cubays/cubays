#pragma once
// A number for every open project (cubays.exp.project `key`): the same while the project stays open, never given to another
// one while Cubase runs. UI thread.
#include <cstdint>

namespace cucu::projectkey {

// The number of the open project `root` (MRoot), given at the first call for it. 0: it cannot be told (Cubase would not
// report the project's end), or `root` is not in Cubase's list of open projects.
uint64_t of(void* root);
void stop();       // detaches from Cubase; of() answers 0 from then on

} // namespace cucu::projectkey
