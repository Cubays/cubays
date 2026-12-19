#pragma once
// Pure part of the "Cubays is inactive on this Cubase build" notice (notice.h startInactive): whether it applies and what it says.
// No Cubase, no map: the core selftest (loader/selftest/service_selftest.cpp) runs it offline.
#include <string>
#include <vector>

namespace cucu::inactive {

// The running Cubase is not the build Cubays was made for. `running` is Cubase's file version ("16.0.10.208"), `supported` the
// build the symbol map was made from (sym::supportedBuild: a whole version "16.0.5" or one build "16.0.10.208"); the same
// comparison as the symbol map's exact check (sym::logic::sameBuild). False when either is unknown: there is nothing to say.
bool applies(const std::string& running, const std::string& supported);

struct Text {
    std::string title;
    std::vector<std::string> lines;   // the first is the answer, the rest are what to do
};

// The notice's words in English or Simplified Chinese, with both builds in them.
Text text(bool zh, const std::string& running, const std::string& supported);

} // namespace cucu::inactive
