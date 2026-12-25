// The setting under a modulator: a value of a plug-in or a channel that a modulator moves has a setting beside it, the value it moves around
// (cb::modRootValue). UI thread; the calls into Cubase's objects under SEH, by the caller of the edit.
#pragma once
#include <cstdint>
#include "cubase.h"

namespace cucu::modulated_setting {

void performed(void* effect, uint32_t paramId, double v);      // an open edit has written the parameter, 0..1
void ended(void* effect, uint32_t paramId);                     // that edit is over
void written(void* value, double v);                            // a value was edited in one go
void keep(void* device, const cb::ModParam& p, double v);       // v is its setting, as soon as and as long as a modulator is on it

// cb::modRootValue, and while Cubase has not taken what was written yet, that.
int  read(void* device, const cb::ModParam& p, double* out);
void guardQueue();                                              // the core's start: orders the settings on their way into Cubase's queue
void stop();                                                    // shutdown

} // namespace cucu::modulated_setting
