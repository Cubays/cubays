#pragma once
// What the two files of the core service cubays.exp.history share: the calls into Cubase (service_history_host.cpp) and the
// functions a mod calls (service_history.cpp). UI thread. Nothing here catches a fault: its caller reads under one guard.
// Everything only reads, and what comes from Cubase is borrowed for the call: copied before it returns, never referenced.
#include <string>
#include <vector>
#include "service_history_logic.h"

namespace cucu::service::history {

using namespace logic;

bool resolveHost(std::string& why);

struct Listed { void* action = nullptr; Row row; };
enum class Found { Rows, NoProject, Unknown };          // Unknown: the history is not what it should be, so nothing is said about it
// The rows of a history of the active project, the newest first.
Found listRows(int which, std::vector<Listed>& out);
// Of these at least the ones pointOf() looks at: of the Edit History no others are read.
Found listEnds(int which, std::vector<Listed>& out);
// The row `id` of the Edit History, without reading the others again while nothing changed in it. `row`: good for this call;
// nullptr: the history has it no more.
Found findEditRow(uint64_t id, const Listed*& row);
uint64_t projectOf();                                   // names the active project; 0: none
int32_t  secondOfDayNow();

std::string descriptionOf(void* action);                // Cubase's own; "": none

struct Change {
    int      kind = CU_HIST_MIX_OTHER;
    uint32_t flags = 0;
    uint32_t tag = 0;
    uint64_t device = 0, channelId = 0;
    CuTrack  track = nullptr;
    double   oldNorm = 0, newNorm = 0;
    std::string channel, deviceName, value, oldText, newText;
};
// `all`: the rows of the MixConsole History; `row`: one of them.
std::vector<Change> mixChangesOf(const std::vector<Listed>& all, const Listed& row);

// `row`: from findEditRow, in the same call.
std::vector<Item> editItemsOf(const Listed& row, bool& truncated);

} // namespace cucu::service::history
