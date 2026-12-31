English | [简体中文](CHANGELOG.zh-CN.md) | [繁體中文](CHANGELOG.zh-TW.md) | [日本語](CHANGELOG.ja.md)

# Changelog

## 1.3.0 - 2026-12-31

### Changed
- Enable compiler optimization for RelWithDebInfo builds with both Ninja and NMake
- Start Cubase about ten seconds faster with Cubays installed, with or without mods
- Start Cubase several seconds faster with Cuantify and Currentern on, and switch them on in a running Cubase without a freeze of several seconds
- Show names, states and errors on Cubays' pages, notices, dialogs and tooltips, without sentences that explain how things work

### Added
- Mods can show a status light next to their name in the Cubays tab strip.
- Extend the experimental core service `cubays.exp.plugins` for mod authors: a mod can find the instrument of a track, read the name and the parameters of an instrument or insert (value, text, modulated or not, automation Read and Write), and change the parameters of an instrument; `statePrint` gives one number for a plug-in's whole state, and the name of its preset (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.arrange` for mod authors: a mod can convert between bars, beats and seconds, read MIDI parts and notes, and create or edit tracks, MIDI parts and notes as one row of Cubase's Edit History; it can also read, write and delete the controllers of a MIDI part (CC, pitch bend, aftertouch, program change), with ramps and curves, copy, move, rename and mute parts, reorder and colour tracks, handle Track Versions, list every track with its folder and the number Cubase shows, hidden ones and those in closed folders too, create folders and every other kind of track and move tracks into them, and list the rows of the Edit History and go back to before a row of its own in one go, as long as every newer row is its own too; `partContent` and `trackContent` tell whether a part, or a track it created, holds more than the other reads show and how many places share a part, and `trackDelete` and `rowUndo` answer BUSY while a text field of Cubase is open (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.mixer` for mod authors: a mod can read and set volume, pan, mute and solo of a mixer channel, and see beforehand whether automation or a solo would take the value back and which linked channels move along; `CuMixChannelInfo.leadsValues` names the values of a channel that take other channels along even when only this one is to change (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.image` (`cubays/service_image.h`) for mod authors: a mod can load a picture file (PNG, animated PNG, GIF, WebP, JPEG) and draw it into its canvas, still or as a loop, with soft transparency and at any size (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.chain` for mod authors: a mod can find installed plug-ins, load, replace and remove inserts and instruments, put a plug-in back with its state, read and set the sends and the output of a mixer channel, move inserts to another slot, and read and set the MIDI output and channel of a track (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.modulation` (`cubays/service_modulation.h`) for mod authors: a mod can connect a modulator to a plug-in parameter, the volume, the pan or a send, with depth and polarity; `cubays.exp.chain` adds, removes and bypasses the modulators, and `cubays.exp.plugins` changes their values (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.quick_controls` (`cubays/service_quick_controls.h`) for mod authors: a mod can read what the Quick Controls of any track and plug-in point to, point them elsewhere, and hear which control the user moves in a plug-in's window (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.automation` (`cubays/service_automation.h`) for mod authors: a mod can read and write the automation curves of volume, pan, mute, sends and of insert and instrument parameters, and switch Read and Write; curves are written in an edit of `cubays.exp.arrange`, so a curve, its track and its notes can be one row of Cubase's Edit History (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.song` (`cubays/service_song.h`) for mod authors: a mod can play, stop and locate, set the locators and Cycle, set the tempo and the time signature at the start of the song, put a WAV or AIFF file onto a new audio track, and render a range of the mix or of chosen tracks to a WAV file (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.audio` (`cubays/service_audio.h`) for mod authors: a mod can read the audio events of the project, and cut, move, copy, trim, delete, bring back, fade, crossfade, transpose, stretch, mute and name them, in one row of Cubase's Edit History with tracks, notes and automation (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.global` (`cubays/service_global.h`) for mod authors: a mod can read and write tempo changes, ramps and time signatures anywhere in the song, the chords of the Chord track and the sections of the Arranger track, and add, change and delete markers (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.time` (`cubays/service_time.h`) for mod authors: a mod can put empty bars into the song, take bars out and copy bars to another place, over all tracks or some, with automation, tempo, time signatures, markers, chords and sections; `cubays.exp.arrange` and `cubays.exp.audio` cut, glue and repeat MIDI parts and audio events (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.expression` (`cubays/service_expression.h`) for mod authors: a mod can read and write Note Expression, expression maps and articulations of the notes and parts of the song (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.pattern` (`cubays/service_pattern.h`) for mod authors: a mod can see the pattern events of a track and read the patterns they play, with their lanes and steps (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.modifiers` (`cubays/service_modifiers.h`) for mod authors: a mod can read and set the MIDI Modifiers of a track and of the layers of an instrument stack, and `partCopyShared` of `cubays.exp.arrange` puts a shared copy of a MIDI part onto another track (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.view` (`cubays/service_view.h`) for mod authors: a mod can see what is selected, select tracks, MIDI parts and notes for the user and put the selection back, and show a track, a stretch of time or a part in its editor (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.history` (`cubays/service_history.h`) for mod authors: a mod can read what changed in the MixConsole History and the Edit History, and `keepApart` of `cubays.exp.mixer_history` keeps a mod's change and the user's next move on the same value in two rows (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.project` (`cubays/service_project.h`) for mod authors: a mod can ask which project file is active and check before an edit that a preview still belongs to it; `key` is a number for every open project, also one that was never saved, which stays the same until the project is closed and is never given to another one while Cubase runs, and `name` is the project's name as its window title shows it, for display (thanks to CartersofBarbel) (internal change, nothing changes for users)
- Add `enableHooks` to core service `cubays.internals` for mod authors: the hooks a mod installs while it starts now become active together, and this makes them active at once (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.backdrop` (`cubays/service_backdrop.h`) for mod authors: a mod can stand a picture behind the events of the Project window and the notes of the Key Editor, where it stays while the content scrolls, zooms or plays (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.marks` (`cubays/service_marks.h`) for mod authors: a mod can put a thin frame around events and around tracks in the Project window without changing their colours (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.meters` (`cubays/service_meters.h`) for mod authors: a mod can read the level meters of the mixer channels, and learn where in the song channels went over 0 dB, how far and how often (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.popup` (`cubays/service_popup.h`) for mod authors: a mod can open small controls over one of Cubase's views that never take the keyboard, and name the few keys they take while they are open (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.commands` (`cubays/service_commands.h`) for mod authors: a mod can list Cubase's own commands and the user's macros with their keys, ask whether Cubase would take one now and which window it goes to, and run one as its key does (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.sampler` (`cubays/service_sampler.h`) for mod authors: a mod can make a Sampler Track, load a sound into it, and read and set its controls (internal change, nothing changes for users)
- Extend the experimental core service `cubays.exp.arrange` for mod authors: a mod can rename a Track Version, make Sampler Tracks with `trackCreate`, and undo Cubase's Edit History down to a row of its own, also through rows of others (internal change, nothing changes for users)
- Extend the experimental core service `cubays.exp.audio` for mod authors: a mod can change the clip of an event as Sample Editor > Definition does (Follow Tempo, tempo, time signature, length in bars), read and write the volume curve in an event and the shape of its fades, run Cubase's Direct Offline Processing on events, and move audio parts and clips that follow the tempo to places with another tempo (internal change, nothing changes for users)
- Extend the experimental core service `cubays.exp.song` for mod authors: an import says whether the sound keeps its own length or follows the tempo, and a render has the project's sample rate and 24 bit (internal change, nothing changes for users)
- Add the experimental core service `cubays.exp.mixdown` (`cubays/service_mixdown.h`) for mod authors: a mod can have Cubase export a range of several channels at once, one WAV file for each, with a tail and in each of the effects modes of Export Audio Mixdown (internal change, nothing changes for users)
- Add buttons to a mod's settings for mod authors, and choices whose options the mod supplies while it runs (`button` and `liveOptions` in `mod.json`, experimental core service `cubays.exp.settings`) (internal change, nothing changes for users)
- Show the full version of a pre-release of Cubays, such as 1.3.0-pre.1, in the log and on Settings > Mods
- Add `CU_FLOATWIN_TASKBAR` for mod authors: a mod's window can have its own button in the taskbar, and stays open when projects are opened, closed or switched

### Fixed
- Stop the data a mod keeps for a project (such as Terminal's history) getting lost or ending up with another project after Back up Project, Save As, Save New Version, with two projects open, or when a new project is saved beside a deleted one
- Fix Cubase taking up to minutes longer to start or to close with Cubays while other programs keep the processor busy
- Try again when a setting, key command or project data cannot be saved because its file is in use for a moment, instead of losing the change
- Stop a mod's window coming back at the place before the last one until Cubase is restarted
- Stop a mod's window staying open while Cubase switches to another project
- Stop mods taking an open automation lane or take lane for a track of its own: the track list (SDK `trackList`) no longer holds lanes, and with a lane selected the active track is the track it lies under
- Stop Cubays missing the crash or hang of a Cubase that was started while an older one, hung while closing, was still there
- Fix a parameter that a mod changes while Cubase is stopped falling back to its old value in HALion 7, HALion Sonic and Groove Agent SE
- Stop Cubase standing still for some seconds the first time a mod uses a part of Cubays, such as reading tracks, parts or audio events
- Stop the MixConsole History from no longer recording after a fader is moved and its track is removed right after
- Stop a possible crash of Cubase when a mod such as Cunductor had used a part or an audio event and Cubase then dropped it from its history
- Stop a possible crash of Cubase when a mod such as Cunductor removes a track right after its channel strip, inserts or instrument were changed, for example when a round is taken back
- Give the group and FX tracks that a mod such as Cunductor makes their audio channels: a send into such an FX track was silent, and a track routed into such a group made Export Audio Mixdown freeze Cubase
- Stop a fader going back to an older setting when a mod such as Cunductor adds a modulator to it that had one before
- Keep the level a mod such as Cunductor sets on a send that a modulator moves
- Stop a fader or another value that a modulator moves jumping, on its own, to the setting of another modulated one, for example a bass at -3 dB to the +1 dB of a group: a fault of Cubase itself with two or more modulated values
- Keep a value at its setting outside the bars where a mod such as Cunductor writes a curve on it while a modulator moves it, not at where the modulator had it just then
- Stop the notes of a MIDI part ending up far away from each other, once the project was saved and opened again, after a mod such as Cunductor had copied the part between a track in bars and one in seconds (linear time base): such a copy is refused now

## 1.2.1 - 2026-12-20

### Changed
- Move the getting-started guide for mod authors into the mod template, and reorganise the mod author guide (MODS.md)
- Update the roadmap: Cunductor (AI assistants working with Cubase through MCP) is now in progress for 1.3.0, and Cunity, or another idea, moves to 1.4.0

### Added
- Add `cubays-preview`, a tool for mod authors that draws a mod's canvas without Cubase, as a picture or in a live window that follows the mod while you build it; it is built from the public repository (`tools/preview`)

## 1.2.0 - 2026-12-19

### Changed
- **Breaking:** Drop support for Cubase 16.0.5: update Cubase to 16.0.10, or keep Cubays 1.0 while you stay on Cubase 16.0.5
- A mod that is switched off, not made for the running Cubase build or uninstalled no longer lists its key commands in Cubase's Key Commands page from the next start; its key bindings are kept and come back when the mod is on again (also after a mod you switched off while Cubase ran and several restarts later), and a notice tells you when a key was given to another command meanwhile and so could not be put back
- Uninstalling a mod that has kept key bindings asks, like for its settings, whether to delete them too (kept by default; they go only once the mod's files really go)
- Show the Notify only update notice for 30 seconds (was 5)

### Added
- Support Cubase 16.0.10 (16.0.10.208), the one Cubase build this version runs on; on any other build Cubays stays inactive
- Show a small notice at the lower right once per Cubase start when Cubays is inactive because Cubase is another build: it names the supported build and the running one, and stays until you close it with its cross
- Add Restore Defaults to every mod that shows settings on Settings > Mods and the Mods tab, and to the Cubays section: after a question (Cancel is the default) it puts the settings shown there back to their defaults, a running mod follows at once, and a setting at its default follows a later change of the default; what a mod remembers on its own (window sizes, dividers), its key commands and its project data stay, and the button gives way to a line saying so while everything is at its default
- Add experimental core services `cubays.exp.plugins` (`cubays/service_plugins.h`) and `cubays.exp.mixer_history` (`cubays/service_mixer_history.h`): a mod can list plug-ins, read and restore their VST3 state and take part in MixConsole History without touching Cubase internals; they are offered only on a Cubase build whose symbol map is verified
- Add experimental core services `cubays.exp.color`, `cubays.exp.color_popup` and `cubays.exp.skin` (`cubays/service_color.h`, `cubays/service_color_popup.h`, `cubays/service_skin.h`) for mods: the project colour set, track colours, Cubase's colour popups with live preview, the native colour picker and skin value / window helpers, so a mod no longer has to touch Cubase internals for them (internal change, nothing changes for users)

### Fixed
- Stop installing, updating or uninstalling a mod failing now and then when anti-virus or the search indexer briefly opens the mod's new files

## 1.0.0 - 2026-12-18

### Added
- Add Check for updates to Settings > Mods: it looks on GitHub for a newer version of Cubays and of every mod that names its repository, and shows the answer on the page
- Check for updates by itself about 20 seconds after Cubase starts, never in safe mode, and show the answer for a few seconds at the lower right; Settings > Mods > Cubays sets it to Off, Notify only (the default) or Install, and how often it runs (every start, daily or weekly)
- Add an Install mode for automatic updates: a new mod version is downloaded in the background, checked and put in place at the next Cubase start, before any mod loads; Cubays itself is only ever notified; a Fixes only target takes patch releases inside the installed major.minor and only notifies about newer minor or major versions; while it runs, a popup at the lower right says "Installing update for" the mod, shows the progress and has a Cancel button that stops it and leaves the installed version untouched; an update cut short while unpacking (Cubase closed, a crash) is discarded at the next start and never replaces the working mod
- Add an Auto update switch to each mod on Settings > Mods, on by default: a mod with it off is only notified about new versions, and installing an older version of a mod turns it off so the next automatic install does not undo it
- Add Choose version to each mod and to Cubays on Settings > Mods: it lists the repository's releases and installs the one you pick, an older one included after a confirmation that warns that settings saved by the newer version may not be understood; versions that need a newer Cubays are shown disabled
- Add Download mirrors to Settings > Mods > Cubays: URL prefixes (none by default) that downloads try in order before GitHub itself, while release data and checksums come from GitHub first; the setting says a mirror is trusted for what it serves when GitHub is unreachable; release data a mirror served is used for that check only and never kept, and download addresses are accepted only on GitHub's own hosts
- Add Install Update for a mod or Cubays that has a newer version: it downloads the release, checks it against its published sha256 and installs it; a mod you switched off stays off, and Cubays starts its setup, which asks you to close Cubase
- Add Changelog for each mod and for Cubays on Settings > Mods: what changed in each version, in Cubase's language, with the versions of an available update on top marked as not installed
- Refuse a mod zip whose `mod.json` `minCubays` is newer than the running Cubays, and say which versions are involved
- Let mods ask the core for a service by name and version (`host->service`, one header per service in `cubays/`), so new Cubase functions for mods no longer need a slot in `CuHost`
- Add the first service, `cubays.internals` (`cubays/service_internals.h`): tells a mod whether the symbol map is verified for the running Cubase build and why not, checks whether an address is Cubase code and how many slots a Cubase vtable has, and copies memory without crashing on a bad pointer
- Let mods type into text fields they draw in docked panels without Cubase key commands firing (`canvasTextInput`): letters and Space go to the field, which keeps every key like Cubase's own text fields (Ctrl+S, F-keys and Alt+letter do nothing while it has input), and every shortcut works again as soon as the field is left, a click lands elsewhere, Cubase is deactivated, a dialog or menu opens, the panel is hidden or the mod reloads
- Add Introduction to a mod's row on Settings > Mods and the Mods tab when the mod bundles an intro page (`docs/index.html`): it opens that page from the installed mod's folder in your web browser, offline and always matching the installed version; a mod without one shows nothing
- Ask before Install .zip on Settings > Mods or the Mods tab installs a mod: a mod is executable code that runs inside Cubase with your rights, so the question names the mod, its version and author from its `mod.json` and says to install mods only from sources you trust; Cancel is the default and installs nothing, and updates installed by the update check are not asked

### Fixed
- Keep a symbol map written for another Cubase build (`maps\<version>.json`) from mixing in the built-in map's addresses and offsets: what it does not list is found by signature only or stays off, instead of turning Cubays off for that whole build
- Stop Cubase crashing when you click the Mods tab in the Lower Zone after hiding it while it was open and showing it again in Settings > Mods > Cubays
- Stop the Mods tab and Settings > Mods from taking about a second to build every time they are opened with the Chinese interface: the lines of a changelog are now made only when its switch is turned on (the page keeps its scroll position whenever it is rebuilt while you read it, and a mod that was open stays open and is no longer cut short at the bottom), and Cubays keeps the widths Cubase measured for Chinese text, so the first open takes about 0.13 seconds and every open after it under 0.02

## 0.20.0 - 2026-12-15

### Changed
- Show the Mods tab as its own Lower Zone tab beside MixConsole, with the same page as Settings > Mods and its own search
- Say "turns off after Cubase restarts" in the restart notice when a mod that hooks into Cubase is switched off

### Added
- Add a Cubays section to Settings > Mods to show the Mods tab in the Lower Zone or hide it
- Add an Uninstall button to each mod on Settings > Mods that also offers to delete the mod's project data and its settings; a mod that hooks into Cubase keeps running and is removed at the next start

## 0.18.3 - 2026-12-14

### Fixed
- Show each mod's name and author in Settings > Mods exactly as the mod wrote them, instead of Cubase translating a name that matches one of its own phrases (the mod "Custom" no longer reads "自定义" in a Chinese Cubase)

## 0.18.2 - 2026-12-14

### Fixed
- Show the Mods tab in the Lower Zone again

## 0.18.1 - 2026-12-14

### Changed
- Hide development helpers (the Lower Zone Mods tab, Widget Samples in Settings > Mods, and startup scene colour dumps) in normal sessions
- Cap `cubays.log` at 10 MB with in-session rotation, write Info and higher entries by default, clean up stale per-process logs on startup, and open the active instance's log from the Log button

### Added
- Show the Cubays version in Settings > Mods and embed Windows version info in `CubaysCore.dll` and `ui.dll`
- Support localized `{"en", "zh"}` mod `name` entries in `mod.json`, falling back to English

### Fixed
- Unbind popped-out mod tabs, Inspector sections, and mod controllers cleanly during shutdown so Cubase does not call into exited mods while closing
- Translate mod load and fault error messages and Lower Zone unloaded-tab placeholders into Chinese when Cubase is in Chinese, showing the mod's display name instead of its ID in placeholders
- Wrap mixed CJK and Latin text cleanly in Settings > Mods notes instead of breaking awkwardly at boundaries
- Match full-width spaces and Unicode or full-width letter case in the Settings > Mods search box, show a visible placeholder inside the field, and update the displayed mod count as you filter

## 0.18.0 - 2026-12-14

### Added
- Notify mods when a plug-in announces parameter list or title changes (`CU_EVENT_PARAMS_CHANGED`), so parameter views stay current without reselecting the track

### Fixed
- Fall back to Cubase's own slot display name when a plug-in's factory name is unavailable instead of showing a 32-character hex ID, and stop logging a diagnostic line for every plug-in node
- Reuse a single Direct2D round-cap stroke style across knob arc draws to reduce per-frame allocation overhead

## 0.17.1 - 2026-12-14

### Changed
- Ask before installing a `.zip` over an installed mod, naming both versions, and warn clearly when the incoming version is older; Cancel leaves the installed mod untouched
- Keep a mod switched off after you install an update over it, and say so in the result (plus the restart note when the new version needs one)
- Turn diagnostics logging off by default

### Fixed
- Keep the Settings > Mods page available when a Cubase update changes an internal only used for diagnostics, instead of disabling the whole page
- Stop writing what you type in the Mods search field, and the values you set in mod settings, to the log
- Refuse a mod `.zip` that contains two `mod.json` files

## 0.17.0 - 2026-12-14

### Changed
- Stop a mod for the session with a non-blaming status when a Cubays core fault interrupts its callback
- Keep an unreadable `mods.json` untouched on disk (preserving in-memory crash entries for the session) and move an unparseable `mods.json` aside to `mods.json.corrupt` instead of overwriting settings

### Added
- Show a crash guard prompt on the next start after Cubase closes unexpectedly: names the mod that was running (if any) and lets you start without that mod (moving it to `mods.json` `"crashed"` until re-enabled in Settings > Mods), start without mods for the session, or start normally; defaults to starting without mods after two unattributed crashes in a row
- Add Cubays safe mode (`CUBAYS_SAFE=1`, the Start Menu shortcut `Cubase (Cubays safe mode)` created on install, or choosing "Start without mods" in the guard prompt; holding `Shift+C` at start is also wired in, not yet hand-tested) so user mods stay unloaded for the session, with the active reason shown in Settings > Mods and the Lower Zone Mods tab
- Catch faults inside Cubase dispatched by a mod's nested dialog loop: close the unwound dialog boxes and re-enable affected windows cleanly, stop the mod for the session without blaming it, put Cubase into unstable mode, and offer the save-a-copy Restart notice
- Catch calls or tail jumps through a null or invalid function pointer from a mod callback and attribute the fault to the calling mod

## 0.16.4 - 2026-12-13

### Fixed
- Keep the card and row frame borders in sync with an embedded plug-in GUI while resizing it from its own corner grip, including when the Modulators divider is fixed or in the Lower Zone
- Forward middle-button drag over a hosted Modulators panel to the owning canvas so middle-button panning works across the panel as well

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
