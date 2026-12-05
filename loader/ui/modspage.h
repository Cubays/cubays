#pragma once

// Settings -> Mods as a native page: a skin template generated from the installed
// mods (skinui) bound to one controller of this module, so every control is a real
// Cubase widget. Registered with the loader as the page provider; without it the
// loader shows its own canvas page.
namespace cucu::modspage {

void start();   // module loaded: become the Settings page provider
void stop();    // module unloading: withdraw

} // namespace cucu::modspage
