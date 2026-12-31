#pragma once
// The calls of cubays.exp.commands into Cubase (service_commands_host.cpp). UI thread; a fault is caught inside, but for run.
#include <functional>
#include <string>
#include "service_commands_logic.h"

namespace cucu::service::commands {

bool resolveHost(std::string& why);

struct Command {
    void* object = nullptr;                         // GCommand*: the manager keeps it, but only for this call
    bool macro = false;
    std::string category, name;
};
struct Shown { std::string category, name; };       // in Cubase's language

// Every command in Cubase's order; `each` answers false to end it. False: Cubase faulted, or its list is not what it should be.
bool eachCommand(const std::function<bool(const Command&, const std::function<Shown()>&)>& each);
bool stepsOf(const Command& macro, const std::function<bool(const Command&, const std::function<Shown()>&)>& each);
std::vector<std::pair<std::string, std::string>> keyBindings();      // category, a line break and name; the key as text
int  wouldTake(const Command& c);                   // 1, 0; -1: Cubase faulted
// What a bound key press ends in; may return only after a dialog was answered. Not guarded, as keycmd::runCommand. -1: Cubase
// does not run it now; 0: nothing took it; else it was taken.
int  execute(const Command& c);

std::vector<Window> openWindows();                  // of Cubase, those that have a title bar with a text; from the top
std::string frontWindow();                         // the title of the one a command goes to; "": none
uint64_t clockMs();

} // namespace cucu::service::commands
