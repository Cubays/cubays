#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <cubays/cubays.h>

namespace cucu::style {

struct Font { std::wstring face; float size; bool bold; };

void     setCubaseDir(const std::wstring& dir);   // preview override; empty = exe folder
void     load();                                   // reads Cubase's skin.srf + style.json
CuColor  color(CuColorRole r);
// Live AppUI scene (Settings > Appearance). Call on the UI thread (core ticker): reads the scene colour,
// mode and contrast and, when they changed, recomputes the scene-bound roles (measured palette while the
// scene cannot be read; style.json overrides win either way) and runs the onRolesChanged listeners.
// True when the roles changed.
bool     pollScene();
void     onRolesChanged(void (*fn)());             // e.g. repaint every canvas
CuColor  skinColor(const char* name, CuColor fallback);
uint32_t iconGlyph(const char* name);
const Font& font(CuFontRole r);
std::wstring iconFontPath();                       // <Cubase>\Fonts\Steinberg Icons.ttf
std::wstring iconFontFamily();                     // "Steinberg Icons"
std::wstring skinPath();                           // <Cubase>\Skins\skin.srf
// style.json "nativeSettingsPage" (default true): the Settings Mods page is built
// from Cubase's own widgets; false shows the canvas manager there instead.
bool nativeSettingsPage();
// style.json "developer": true or CUBAYS_DEV=1 in the environment: enables dev-only UI
// (Lower Zone Mods tab, Settings > Mods Widget Samples).
bool developerMode();

// Read one file out of an SRF3 archive (Cubase skin format).
bool srfRead(const std::wstring& srfPath, const char* entry, std::string& out);
// Read one file without keeping the archive cached in memory.
bool srfReadOnce(const std::wstring& srfPath, const char* entry, std::string& out);
// Calls `fn(entryPath, xmlContent)` for every .xml entry in an SRF3 archive (reads the file once, drops it after).
bool srfForEachXml(const std::wstring& srfPath,
                   const std::function<void(const std::string&, const std::string&)>& fn);

} // namespace cucu::style
