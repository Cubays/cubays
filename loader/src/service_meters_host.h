#pragma once
// What "cubays.exp.meters" asks of Cubase (service_meters_host.cpp). UI thread. A call that faults is caught and ends the service for
// the session: broken() stays true.
#include <cstdint>
#include <string>
#include <vector>
#include "service_meters_logic.h"

namespace cucu::service::meters {

struct Found { void* dev = nullptr; uint64_t id = 0; };          // VSTChannel*

bool resolve(std::string& why);                                   // checks everything, hooks nothing
bool broken();

int  find(uint64_t id, Found& out);                               // CuMetersStatus; only of the active project, with a level
int  findAll(std::vector<Found>& out);
int  read(void* dev, Levels& out, bool all);                      // OK, NO_LEVEL or UNAVAILABLE; not `all`: only what a watch needs
bool stillIs(const Found& channel);                               // the object at dev has this id

// `onUpdate(dev, ms)` runs after Cubase has written the meters of a channel, about 60 times a second for each of them, while listening;
// `ms` is the same for all channels of one round.
bool install(void (*onUpdate)(void* dev, int32_t ms));            // once; false: the hook is not in, the log says why
void listen(bool on);

double clock();                                                   // seconds
bool   cursor(bool& playing, double& seconds);
bool   toPpq(const std::string& mod, std::vector<double>& seconds);    // in place

void onProjectChanged();                                          // from model.cpp, service_meters.cpp has it

} // namespace cucu::service::meters
