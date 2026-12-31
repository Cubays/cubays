#pragma once
// What "cubays.exp.modifiers" asks of Cubase (service_modifiers_host.cpp). Nothing here catches a fault. UI thread.
#include <cstdint>
#include <string>
#include <cubays/service_modifiers.h>

namespace cucu::service::modifiers {

// Whose modifiers: PMidiChannel* and TrackParaEffect*, borrowed.
struct Owner {
    void* channel = nullptr;
    void* effect = nullptr;
    bool  layer = false;
};

bool resolve(std::string& why);
int  find(CuTrack track, int32_t layer, Owner& out);        // CuModifiersStatus
void read(const Owner& o, CuModifiers& out);                // all but structSize
void write(const Owner& o, const CuModifiers& want, uint32_t fields);
bool canWrite();                                            // no dialog, list or Undo, and no keys held with which Cubase writes to every selected track

} // namespace cucu::service::modifiers
