English | [简体中文](CHANGELOG.zh-CN.md)

# Changelog

## 0.16.3 - 2026-12-13

### Fixed
- Avoid full synchronous plug-in repaints on every inner-scroll step of a tall embedded GUI so heavy OpenGL and JUCE plug-ins scroll smoothly while still painting the newly exposed edge
- Preserve pending canvas repaints when a layout batch flushes during a nested loop inside a canvas paint

## 0.16.2 - 2026-12-13

### Fixed
- Keep embedded plug-ins clipped at a window or Lower Zone edge repainting smoothly without trails while scrolling or dragging the divider
- Keep embedded plug-ins and canvas updates running while a Cubase popup menu is open from an embedded top bar
- Give newly embedded plug-ins without an early resize request the full settle window before showing, preventing size jumps on open

## 0.16.1 - 2026-12-13

### Changed
- Speed up floating-window opening and closing: paint the window content right away on show, hide the frame before teardown, cache mod settings between unchanged reads, and present canvas frames without blocking on vblank
- Reduce stutter when moving or scrolling multiple embedded plug-in GUIs and Modulators panels together by batching child-window moves, coalescing canvas repaints, and shortening the embed open settle delay
- Reuse the track Quick Controls lookup within the same tick so open drawers avoid redundant work

### Fixed
- Guard floating editor windows mid-close against re-entrant owner destruction and unhook the window-close hook before teardown
- Recognize sizable Cubase modal dialogs with a maximize box when tracking modal ownership

## 0.16.0 - 2026-12-13

### Changed
- Route the Settings > Mods category's template extensions through the shared skin-extension engine instead of a separate redirect hook, so Settings templates compose cleanly with mods and across skin reloads
- Mods built for Cubays 0.16.0 need Cubays 0.16.0 or later (an older Cubays refuses them with the reason shown); mods built for 0.15.x and earlier keep working

### Added
- Let a mod extend Cubase's own skin templates (`skinTemplateExtend` / `skinTemplateRemove`) and register named view factories (`skinViewRegister` / `skinViewUnregister`) that compose across mods, survive skin reload and revert cleanly on mod unload, plus set text values on skin controllers (`valueSetText`) and refresh the Project Colors Setup page (`colorSetPageRefresh`)
- Add Cubase 16.0.5 colour-palette, track-colouring and colour-picker symbols to the symbol map for Layer 3 mods
- Let a mod put its own steps on the project's Edit History: Ctrl+Z / Ctrl+Shift+Z, Edit > Undo / Redo and Edit > History undo and redo them like Cubase's own, and a group joins Cubase commands and the mod's steps into one History row (SDK `undoPush`, `undoGroupBegin`, `undoGroupEnd`, `undoGroupAbort`, `undoInProgress`); a group a mod leaves open is committed under the mod's name instead of blocking Ctrl+Z

## 0.15.0 - 2026-12-13

### Added
- Let a mod toggle "Always on Top" on its floating windows so they stay above Cubase's own windows without floating over other apps or adding a taskbar button, or revert to ordinary windows that can go behind the project window (SDK `floatWindowSetAlwaysOnTop`)

### Fixed
- Stop closing a plug-in's modal dialog in a floating window from leaving the project window unresponsive when an owned Always-on-Top tool or plug-in window is also open

## 0.14.3 - 2026-12-13

### Added
- Write one line at start-up in the Cubays log naming the core version and the build's git short hash (`Cubays core 0.14.3 (git abc1234)`), so a test build can be told apart without comparing DLL hashes

## 0.14.2 - 2026-12-12

### Fixed
- Stop an embedded plug-in leaving stacked old pictures behind while you drag its own resize corner smaller: the part of the card the plug-in vacates is repainted at once instead of after the plug-in's next repaints

## 0.14.1 - 2026-12-12

### Fixed
- Stop the Modulators panel leaving trails while it moves: dragging the divider, scrolling the rows (scroll bar or wheel) or resizing the window no longer shows doubled dividers, leftover pieces of the panel or blank strips; the panel and what it uncovers are repainted at once

## 0.14.0 - 2026-12-12

### Added
- Let a mod show Cubase's own Modulators panel of any track in its canvas, pinned to that track whatever is selected: the toolbar, the cards with their GUIs, Add Modulator, the card menus, rename, drag reorder, the connections, learn and Cubase's Modulators key commands work as in the Lower Zone, and the panel's open-in-window button opens Cubase's Modulators window (SDK `trackModPanel`, `CU_EVENT_MOD_PANEL_CLOSED`)

## 0.13.0 - 2026-12-12

### Added
- Show the "Restart needed" notice, with its Restart button, when Cubays hits an error in its own code on Cubase's main thread, from the moment the notice starts (an error earlier than that is kept and shown when it starts; errors on other threads are only logged); repeated errors update the one notice and its count
- After an error, make the Restart button first ask whether to save a copy of the open project (Save a Copy, Don't Save, Cancel) in Cubase's own question box: the copy is a new version next to the project (File > Save New Version, or Save As for a project never saved; cancelling that dialog keeps Cubase running with the notice up), so a possibly damaged state never goes over the project file; Cancel or Esc keeps Cubase running with the notice up. The text under the notice offers a copy only when the question will be asked
- After an error, put Cubase into its unstable mode when the restart goes ahead, so the save question Cubase itself asks during the restart saves a new version instead of the project file. This stays on if that question is cancelled: until Cubase restarts, saving makes a new version of the project, auto save is off, and the notice says so; the next start of Cubase then shows its Safe-Start Mode dialog. Where Cubays cannot set this on a Cubase build, the question says Cubase may ask to save the project itself

### Changed
- Change the text under a mod crash from "Save, then restart Cubase." to say a copy of the project can be saved first

## 0.12.0 - 2026-12-12

### Added
- Add a Restart button to the "Restart needed" notice: it runs Cubase's own File > Restart Application, so Cubase asks to save a modified project first and relaunches itself; the button is labelled with Cubase's own text for the command

## 0.11.0 - 2026-12-10

### Added
- Let a mod read and set the buttons of the Inspector's Quick Controls header for a track: Read all, Write all, Get Default QCs from Plug-in (offered only where the track has factory Quick Controls), the Quick Controls on / off button (one setting for all tracks) and whether any slot is assigned (SDK `trackQcHeader`)

## 0.10.0 - 2026-12-05

### Added
- Add a track's modulators (LFO, Envelope Follower, ...) to the mod API, for the selected track and any watched one: list them, and use each as an insert: name, on / bypass, parameters, embedded GUI (SDK `modulatorCount`, `modulatorAt`, `insertKind`)
- Let a mod add, replace, remove and reorder a track's modulators as Cubase's own Modulators tab does, and bypass or remove them all (SDK `modulatorOpenSelector`, `modulatorRemove`, `modulatorMove`, `modulatorsBypassAll`, `modulatorsRemoveAll`)
- Let a mod open Cubase's own Modulators window pinned to any track (SDK `modulatorsOpenWindow`)
- Let a mod start and stop Cubase's own modulation learn from a modulator, as the "+" on its card, ending track Quick Control learn so one touch does not do both (SDK `modulatorLearn`)
- Let a mod touch a plug-in parameter without changing it, so Cubase's learns pick it up from the mod's own controls (SDK `paramTouch`)
- Let a mod list, make, change (depth, polarity, on), move and remove a track's modulation connections, ask which parameters of a plug-in are modulated and by what, and read a modulated parameter's own value (SDK `modulationList`, `modulatorOutputs`, `modulationConnect`, `modulationSet`, `modulationRemove`, `modulationRetarget`, `paramRootValue`)
- Tell mods that use these when a modulation connection is made, removed or changed (SDK `CU_EVENT_MODULATIONS_CHANGED`)

## 0.9.0 - 2026-12-05

### Added
- Add per-project data for mods: a mod can read, write and delete its own keys (JSON text) for the active project, kept on this computer or in a `Cubays` folder inside the project folder that travels with the project (SDK `projectDataGet`, `projectDataSet`, `projectDataDelete`)
- Keep the data when the project file is renamed or its folder is moved; Save As, Save New Version, Back up Project and a copied folder each get their own copy, independent from then on
- Add "Clear for This Project" and "Clear for All Projects" to Settings > Mods for each mod with data, each asking first in Cubase's own question box
- Tell a mod when its data was cleared (SDK `CU_EVENT_PROJECT_DATA_CLEARED`)
- Tell mods that use per-project data when the open project becomes another file: its first save (writes work from then on), Save As, Save New Version (SDK `CU_EVENT_PROJECT_FILE_CHANGED`)
- Add a gear to each mod with settings in Lower Zone > Cubays > Mods: it opens Settings at that mod's section, or brings an open Settings there

## 0.8.0 - 2026-12-04

### Added
- Add a track's own 8 Quick Controls (the Inspector's) to the mod API, for the selected track and any watched one: read each slot's parameter, what it belongs to and its value, assign an insert's parameter, clear one slot or all (SDK `trackQcRead`, `trackQcAssign`, `trackQcClear`)
- Let a mod turn a track Quick Control as the Inspector's knob does, with automation write (SDK `trackQcEdit`)
- Let a mod start and stop Cubase's own Quick Control learn on a track, which also picks up parameters touched in an embedded plug-in GUI (SDK `trackQcLearn`)
- Tell mods that use these when a track's Quick Controls are assigned or cleared, or learn goes on or off (SDK `CU_EVENT_TRACK_QC_CHANGED`)

## 0.7.0 - 2026-12-04

### Added
- Let a mod list every track the project window shows, in project order, with each track's name, colour, type and whether it is enabled, selected and has inserts (SDK `trackList`, `trackInfo`)
- Let a mod watch any track, not only the selected one: its inserts can be read, switched on / off, bypassed and embedded, and keep working while the track is hidden or inside a collapsed folder (SDK `trackWatch`)
- Tell mods that use these when a track is renamed, recoloured, disabled, enabled, deleted or restored, or the track list changes (SDK `CU_EVENT_TRACKS_CHANGED`)

### Changed
- Keep a track's handle across Disable / Enable Track and undo of a delete; a renamed track's name reads new at once

## 0.6.0 - 2026-12-04

### Changed
- Show every zone a mod supports in its Location choice on Settings > Mods (Lower Zone, Right Zone, Left Zone, Channel)
- Mods built for Cubays 0.6.0 need Cubays 0.6.0 or later (an older Cubays refuses them with the reason shown); mods built for 0.5.x keep working

### Added
- Add track Inspector sections for mods: a mod can add its own collapsible section to the Inspector with Cubase's own header, listed in Set up Sections, shown only for the track types it picks and with a height it can change; Cubase keeps its order and expanded state across restarts (SDK `inspectorSectionRegister`, `inspectorSectionUnregister`, `inspectorSectionSetHeight`, `canvasInspectorTrack`)
- Add the Left Zone as a place for mod tabs: a Cubays tab appears beside Inspector / Visibility, or in the narrow Channel column left of the Inspector, while a mod has a tab there, and goes away when none has (SDK `CU_ZONE_LEFT`, `CU_ZONE_CHANNEL`)

## 0.5.1 - 2026-12-04

### Fixed
- Fix Cubase's main window getting a little shorter each time a Cubays tab opened in the Lower or Right Zone, and leaving the maximised state, at 125 % / 175 % display scaling
- Fix a possible crash when a mod reads its settings from a background thread while another mod reloads
- Fix a Cubays tab that could keep the wrong size when Cubase lays out a reopened zone late, or finds the tab's place in the zone a moment late
- Fix a mod crash close to the end of a thread's stack that could leave the thread without its stack overflow protection

## 0.5.0 - 2026-12-03

### Added
- Add the plug-in's own 8 Quick Controls to the mod API, the same ones Cubase's QC strip, Focus QC and MIDI Remote use
- Add Quick Control learn for mods that works on an embedded plug-in GUI
- Let a mod show Cubase's Modulation Connections view in its canvas
- Let a mod open its canvas in an editor window that behaves like the MixConsole or Key Editor (own taskbar button, size and position remembered, Cubase's key commands work in it)
- Let a mod embed a plug-in GUI in such a window, with Cubase's menus, Quick Controls strip and Modulation Connections drawer
- Keep mods built for another Cubays version from crashing Cubase: an older mod gets only the functions it knows, a newer one is refused with the reason shown
- Keep the Project window disabled while a plug-in dialog in an editor window is open, as with the Lower Zone
- Keep a plug-in's open dialog, message box or menu working when its embedded GUI is closed, hidden or its mod reloads
- Add `canvasInActiveProject` to the mod API: whether a canvas is in the active project's window

## 0.4.1 - 2026-12-04

### Fixed
- Fix Cubase's main window getting a little shorter each time a Cubays tab opened in the Lower or Right Zone, and leaving the maximised state, at 125 % / 175 % display scaling
- Fix a possible crash when a mod reads its settings from a background thread while another mod reloads
- Fix a Cubays tab that could keep the wrong size when Cubase lays out a reopened zone late, or finds the tab's place in the zone a moment late
- Fix a mod crash close to the end of a thread's stack that could leave the thread without its stack overflow protection

## 0.4.0 - 2026-12-03

### Added
- Add a text setting type for mods: a mod declares `"type": "text"` in `mod.json` and Settings > Mods shows a Cubase text field for it; clearing the field, or a broken value, falls back to the declared default

## 0.3.1 - 2026-12-03

### Fixed
- Fix the Cubays tab coming back at the wrong size after its zone is closed and reopened (too narrow in the Lower Zone, invisible in the Right Zone) until another tab was selected: it now fills the zone at once

## 0.3.0 - 2026-12-03

### Added
- Add Right Zone support for mod tabs: a Cubays tab appears in the Project window's Right Zone while a mod has a tab there, and goes away when none has
- Add a Location choice (Lower Zone / Right Zone) on Settings > Mods for mods that support both zones; the tab moves at once and the choice is kept across restarts
- Add SDK functions for mods: tabs in a chosen zone (`zoneTabRegisterIn`, `zoneTabUnregisterIn`, `canvasZone`), native child windows that survive tab and zone switches (`childView*`), floating windows owned by Cubase (`floatWindow*`) and the active project's folder (`projectDir`); crash isolation covers their callbacks too

## 0.2.0 - 2026-11-28

### Added
- Add crash isolation for mods: a crash in a mod's code stops only that mod, and Settings > Mods shows it as crashed until it is reloaded
- Put Cubase into its own unstable mode when a crashed mod hooks or patches Cubase, or when the fault is inside Cubase's own code: Cubase shows its native error dialog the first time, Cubays shows a notice naming the mod, and every save becomes a new version file while the original project stays untouched
- Show a note on Settings > Mods when Cubays itself hits a fault and runs on without the failed step
