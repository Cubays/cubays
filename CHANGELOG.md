English | [简体中文](CHANGELOG.zh-CN.md)

# Changelog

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
