#pragma once

namespace cucu::snapshot {

// Canvas and window snapshots for checking the look without a person looking (tools/look/snap.ps1).
// Another process sets Local\CubaysSnapshot (canvases only) or Local\CubaysSnapshotWindows (canvases plus
// every visible top-level window of this process); on the next UI tick every live canvas is painted once more
// into an offscreen bitmap and the screen around each shown top-level canvas (and optionally each window) is
// grabbed. Output: %APPDATA%\Cubays\snap\<stamp>\ (PNGs + manifest.json), snap\latest.txt names the folder,
// then Local\CubaysSnapshotDone is set. Call start() on the UI thread once Cubays is ready.
void start();
void stop();

} // namespace cucu::snapshot
