English | [简体中文](ROADMAP.zh-CN.md)

# Cubays Roadmap

What is being built and planned for Cubays core. These are plans, not promises; the order and scope may change.

For what is already shipped, see [CHANGELOG](CHANGELOG.md).

## Next

- **1.1.0: Cubase access moves into the core**: the Cubase access now scattered across mods moves into the core, and third-party mod authors are asked to follow the same rule (see the mod guide).
- **1.2.0: Cubase 16.0.10 support**.
- **1.3.0 (exploring): Cunity or Cunductor**: one of two ideas, chosen by what users ask for. Cunity: work on one Cubase project together, live. Cunductor: let AI assistants work with Cubase through MCP (the Model Context Protocol).
- Investigate and fix UI stalls when switching or opening projects.
- Show a clear notice on **Settings > Mods** explaining why the core is inactive when running on an unsupported or unverified Cubase build.

## Planned

- **Managing mods on Settings > Mods**: turning off a mod that hooks into Cubase takes effect at once (only updating such a mod still needs a restart), and the notice says what happens and when.
- **Crash guard & safe start**: after an unclean Cubase exit while a mod was running, ask at the next startup whether to start without that mod, without any mods, or normally; add deliberate safe-mode startup (`Shift+C`, Start-menu shortcut, and automatic safe mode after repeated unclean exits).
- **Full localization**: translate Cubays core, **Settings > Mods**, and core documentation into every Cubase 16 language (English, German, French, Spanish, Italian, Portuguese, Japanese, and Simplified + Traditional Chinese), following Cubase's language setting.
- **Release cleanup & UI polish**: move **Widget Samples** behind a developer switch, and finish UI polish (keyboard navigation in Cubays popup menus, knob arc end caps, and light-mode colour fallbacks).
- **Installer graduation**: graduate the Windows setup installer from pre-release to stable, with optional Simplified Chinese wizard support.
- **Mod internals manifest**: a mod declares the Cubase internals it uses in `mod.json` (`"internals"`); the core resolves them before the mod's code runs and, on a miss, keeps the mod inactive with one notice on **Settings > Mods**.
- **Touchpoints on Settings > Mods**: list a mod's Cubase touchpoints and which of them failed on this Cubase build.
- **Check script for mod authors**: check that a mod calls Cubase internals only in `src/cubase/` and that every touchpoint table entry has an anchor and a verified build.
- **Run Cubase key commands by name**: a mod can run any of Cubase's own key commands by category and name, as listed in Cubase's Key Commands dialog; this is the supported replacement for synthesized keystrokes.

## Later / ideas

- **Mods tab in the Right Zone**: a Right Zone place for Cubays' own Mods tab, with a layout made for the narrow zone.
- **Core hot reload**: split the core so core updates can reload without restarting Cubase.
- **Mod tags & crash auto-disable**: add simple tags or categories to organize mods on **Settings > Mods**, and optionally auto-disable a mod after a crash.
