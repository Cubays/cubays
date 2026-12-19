#pragma once
// Named Cubase internals, resolved per build. Built-in map for Cubase 16.0.10.208;
// %APPDATA%\Cubays\maps\<major.minor.patch>.json can add or override entries:
//   { "symbols": { "UIWizard::instance": { "rva": "0x3589f20",
//                    "sig": "40 53 48 83 EC 20 48 8B 05 ? ? ? ? 48 85 C0 75 7E",
//                    "kind": "func" } , ... },
//     "offsets": { "VSTChannel.inserts": 1568, ... } }
// kind: "func"   → address = match + adjust
//       "call"   → address = rel32 target of the E8/E9 at match + adjust
//       "global" → address = rip target of the insn at match + adjust (disp at +dispAt, length len)
// Resolution: unique signature match wins; if the signature is absent or
// ambiguous and the running build equals the map's build, the RVA is used.
#include <cstdint>
#include <string>

namespace cucu::sym {

bool load();                                   // call after hooks::init()
// True only when the running build is the one the map was made from (its "build" matches
// and every signature lands on the recorded RVA). Struct offsets and vtable slots must not
// be used otherwise: a signature can survive an update while a field moves.
bool trusted();
const std::string& trustNote();                // why not, for the log / UI
const std::string& supportedBuild();           // the one build the map was made from (built in, or a maps\*.json that declares "build")
uintptr_t get(const char* name);               // 0 if unresolved
int32_t   off(const char* name, int32_t fallback = -1);
bool      allResolved(const char* const* names, size_t n, std::string& missing);

template <class T> T fn(const char* name) { return reinterpret_cast<T>(get(name)); }

} // namespace cucu::sym
