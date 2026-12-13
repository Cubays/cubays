English | [简体中文](ROADMAP.zh-CN.md)

# Cubays Roadmap

What is being built and planned for Cubays core. These are plans, not promises; the order and scope may change.

For what is already shipped, see [CHANGELOG](CHANGELOG.md).

## Next

- Investigate and fix UI stalls when switching or opening projects.
- Show a clear notice on **Settings > Mods** explaining why the core is inactive when running on an unsupported or unverified Cubase build.

## Planned

- **Managing mods on Settings > Mods**: uninstall a mod from the page; turning off a mod that hooks into Cubase takes effect at once (only updating such a mod still needs a restart), and the notice says what happens and when.
- **Crash guard & safe start**: after an unclean Cubase exit while a mod was running, ask at the next startup whether to start without that mod, without any mods, or normally; add deliberate safe-mode startup (`Shift+C`, Start-menu shortcut, and automatic safe mode after repeated unclean exits).
- **Full localization**: translate Cubays core, **Settings > Mods**, and core documentation into every Cubase 16 language (English, German, French, Spanish, Italian, Portuguese, Japanese, and Simplified + Traditional Chinese), following Cubase's language setting.
- **Release cleanup & UI polish**: remove the legacy Lower Zone **Mods** tab, move **Widget Samples** behind a developer switch, and finish UI polish (keyboard navigation in Cubays popup menus, knob arc end caps, and light-mode colour fallbacks).
- **Installer graduation**: graduate the Windows setup installer from pre-release to stable, with optional Simplified Chinese wizard support.

## Later / ideas

- **Core hot reload**: split the core so core updates can reload without restarting Cubase.
- **Mod tags & crash auto-disable**: add simple tags or categories to organize mods on **Settings > Mods**, and optionally auto-disable a mod after a crash.
