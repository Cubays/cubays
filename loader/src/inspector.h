#pragma once
// Mod sections in the track Inspector (CuHost.inspectorSection*). A section is two zone registry entries: project:leftzone:inspectoraudio:<id>
// (Cubase adds a dynamic item to the Inspector's section list: header, collapse arrow, Set up Sections) and
// project:leftzone:<id> with flags 1 (no Left Zone tab; only so the body lookup finds the provider). The body is a
// native view built from a per-height skin template around the mod's canvas, so the section list sizes it (a new
// height builds the Inspectors that show the section again); the track-type filter is the item's condition. UI thread
// only.
#include <cstdint>
#include <string>
#include <cubays/cubays.h>

namespace cucu::inspector {

bool available();                  // this Cubase build has everything sections need

// 0 ok, -1 bad desc, -2 id taken by another mod, -3 unavailable, -4 Cubase refused, -5 the id is a zone tab's. Registering
// an id the same owner registered before (mod reload) re-binds the open canvases to the new desc.
int  registerSection(const CuInspectorSectionDesc& desc, const std::string& owner);
void unregisterSection(const std::string& id, const std::string& owner);
int  setHeight(const std::string& id, float height, const std::string& owner);   // 0 ok (applied posted), -1 unknown id
int  trackOf(CuCanvas c, CuInspectorTrack* out);                                  // 0 filled, -1 not a shown section canvas
// Section ids and zone tab ids share project:leftzone:<id> (a section's view entry, a Left Zone tab's path): a section
// id, and "inspectoraudio" (the section list's node), is no zone tab id (zonetab.cpp add, -7).
bool sectionIdTaken(const std::string& id);

// Mod lifecycle, as zone tabs (zonetab.h): unloaded -> placeholder; reload -> sections not registered again are
// dropped at endOwnerLoad; disabled / removed -> out of Cubase.
void detachOwner(const std::string& owner);
void removeOwner(const std::string& owner);
void beginOwnerLoad(const std::string& owner);
void endOwnerLoad(const std::string& owner, bool succeeded);
void unregisterAll();              // process shutdown

} // namespace cucu::inspector
