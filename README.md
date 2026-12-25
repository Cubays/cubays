# Cubays

English | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md)

A mod loader for Steinberg Cubase 16. One small component lives inside the Cubase process; mods are folders or `.zip`
files you drop in, and Cubase loads them at start. Mods can add tabs to the Lower, Right and Left Zones, sections to the
Inspector, key commands, settings pages and more, all drawn in Cubase's own colours and icons.

> **Pre-release.** The stable version is [1.2.1](https://github.com/Cubays/cubays/releases/latest). This one is for trying out what comes with 1.3.0, together with
> [Cunductor](https://github.com/Cubays/cubays-cunductor), and it can still change. Cubays tells you when 1.3.0 is out, not when there is another
> pre-release: those are on the [Releases](https://github.com/Cubays/cubays/releases) page. To go back, uninstall Cunductor and run the setup of 1.2.1 over this one.

**Cubays 1.3.0-pre.11**, mod API version 4. It runs on one Cubase build, Cubase Pro 16.0.10.208; on any other build Cubays stays inactive and shows a small popup that names the supported and the running build. Checked on 16.0.10.208: symbol resolution, Settings > Mods, Edit History, saving a project, Quick Controls, and the Insert Rack, Terminal, VST History and Custom mods. Cubays 1.2.0 as a whole was hand-tested on Cubase Pro 16.0.10.208.

> Not affiliated with Steinberg. A licensed Cubase is required; Cubays never touches Cubase's licensing. Forks or mods
> that crack, bypass or tamper with Cubase's licensing are not accepted here.
> Cubase and Steinberg are trademarks of Steinberg Media Technologies GmbH.

- **Cubase's files are not modified.** Cubays adds one component (`Cubays.dll`) to the Steinberg *Shared Components*
  folder, where Cubase loads "Service" components from (Komplete Kontrol and WaveLab Exchange load the same way). Delete
  it and Cubase is stock again.
- **Hot reload.** Mods run from shadow copies, so replacing a mod's files reloads it in about a second, tabs included.
  Switching mods on and off in Settings > Mods takes effect at once.
  A mod that hooks into Cubase needs a Cubase restart to be reloaded or turned off (see Limits).
- **Native look.** Mods draw with Cubase's own colours, fonts and its *Steinberg Icons* font, read from your installed
  Cubase at run time. Nothing of Cubase's is shipped with Cubays.
- **Version tolerance.** Cubase's internal functions are resolved by name from a built-in symbol table (RVA + byte
  pattern); a map file in `%APPDATA%\Cubays\maps\` can add or override entries for another Cubase build.

## Install

1. Download `Cubays-Setup-1.3.0-pre.11.exe` from the [Releases](https://github.com/Cubays/cubays/releases) page. To check
   the download, run `Get-FileHash .\Cubays-Setup-1.3.0-pre.11.exe` in PowerShell and compare the result with the
   `.sha256` file of the same name there (upper or lower case makes no difference).
2. Close Cubase and run it. The setup is not digitally signed, so Windows may say "Windows protected your PC" the
   first time: if the checksum matches, choose **More info**, then **Run anyway**. It needs administrator rights because the component goes into
   `C:\Program Files\Common Files\Steinberg\Shared Components`. The wizard shows the licence, looks for your Cubase 16 folder (and checks the
   version) and installs; there are no other choices.
3. Start Cubase. **Settings > Mods** (below Key Commands) is the home of Cubays: install, switch and reload mods there.
   The log is `%APPDATA%\Cubays\cubays.log`.

To update, run the newer setup over the old one (Cubase closed).

### Automatic updates

Cubays looks on GitHub for new versions of itself and of your mods, by default once a day, shortly after Cubase starts.
**Check for updates** in **Settings > Mods** looks at once. The settings are there too, under **Cubays**:

- **Automatic updates**: Off, Notify only (the default) or Install. Install downloads new mod versions in the background
  and installs them at the next Cubase start, before any mod loads. Cubays itself is only announced: its setup needs
  administrator rights and Cubase closed.
- **Install which updates**: Latest, or Fixes only (1.2.0 to 1.2.1; a new minor or major version is only announced).
- **Check**: Every start, Daily or Weekly.
- **Download mirrors**: up to eight `https://` URL prefixes, separated by spaces; none by default. A download is tried
  from each prefix followed by its GitHub address, then from GitHub itself. Release data and checksum files come from
  GitHub first, and from a mirror only when GitHub cannot be reached; the mirror is then trusted for what it serves, the
  checksum included. Use only addresses you trust.

Each mod also has an **Auto update** switch of its own. A manual downgrade turns it off.

### Uninstall

**Settings > Apps > Installed apps > Cubays > Uninstall** (or run the uninstaller from `C:\Program Files\Cubays`).
Cubase must be closed. It always removes the `Cubays.dll` component and the core (`%APPDATA%\Cubays\runtime`), and then
asks whether to **keep or remove your data** (settings, installed mods, logs, per-project records, the Terminal's
browser data). Silent: `unins000.exe /VERYSILENT` keeps the data, add `/REMOVEDATA` to remove it too.

One thing cannot be found automatically: Cubays keeps a small `Cubays` folder inside the folders of projects that use
mods with per-project data. To clear those, use **Settings > Mods > Clear for All Projects** in Cubase before you
uninstall; otherwise delete the `Cubays` folder in a project by hand when you no longer want it.

## Where Cubays keeps things

| What | Where |
|---|---|
| The component Cubase loads | `%CommonProgramFiles%\Steinberg\Shared Components\Cubays.dll` (the folder named by `HKLM\SOFTWARE\Steinberg\Shared Components\Path`, read only) |
| Core, Settings page, licences | `%APPDATA%\Cubays\runtime\` (`CubaysCore.dll`, `ui\ui.dll`, `licenses\`) |
| Mods | `%APPDATA%\Cubays\mods\<id>\` |
| Settings | `mods.json` (which mods are on, which zone), `tabs.json` (tab order), `settings\<mod>.json`, `window-rects.json`, `keycommands.json` (a backup of the key bindings of Cubays commands), in `%APPDATA%\Cubays\` |
| Logs | `%APPDATA%\Cubays\cubays.log` (+ `cubays.prev.log`; `stub.log` if the component failed to start) |
| Per-project records of this computer | `%APPDATA%\Cubays\projects\<project id>\` |
| Copies for hot reload | `%LOCALAPPDATA%\Cubays\shadow\`, `%LOCALAPPDATA%\Cubays\runtime\` |
| Terminal's browser data (only with the Terminal mod) | `%LOCALAPPDATA%\Cubays\webview2\` |
| Per-project data that travels with a project | `<project folder>\Cubays\` (created only when a mod stores shared data) |
| Uninstaller | `C:\Program Files\Cubays\` and the *Apps* entry |

Cubays writes no other registry values, scheduled tasks, shortcuts or environment variables, and does not edit
Cubase's own configuration. Key bindings you give to Cubays commands are stored by Cubase itself in its
`Key Commands.xml`.

## Mods

Install a mod with **Settings > Mods > Install .zip**, or unpack its folder into `%APPDATA%\Cubays\mods\`. The official
mods, each with its own repository and a release `.zip`:

- [Cuantify](https://github.com/Cubays/cubays-cuantify)
- [Cunductor](https://github.com/Cubays/cubays-cunductor)
- [Currentern](https://github.com/Cubays/cubays-currentern)
- [Custom](https://github.com/Cubays/cubays-custom)
- [Insert Rack](https://github.com/Cubays/cubays-insert-rack)
- [Terminal](https://github.com/Cubays/cubays-terminal)
- [VST History](https://github.com/Cubays/cubays-vst-history)

To write your own, read [docs/MODS.md](docs/MODS.md). A minimal mod is a DLL that exports `CubaysModMain` plus a
`mod.json`, written against the MIT-licensed header `sdk/include/cubays/cubays.h`. Proposals, pull requests and the rules for community mods are in [CONTRIBUTING.md](CONTRIBUTING.md).

New to mods? The [getting-started guide](https://github.com/Cubays/cubays-mod-template/blob/main/GETTING-STARTED.md) in the mod template takes you from the template to your own mod loaded in Cubase.

### After a crash

- A mod that crashes is stopped, Cubase keeps running, and Settings > Mods shows the reason. If the mod hooks into or
  patches Cubase, Cubase is put into its unstable mode: saving makes a new version of the project. Save, then restart
  Cubase.
- After an error, the **Restart** button of the notice first asks whether to save a copy of the project, as a new version
  next to it.
- If Cubase did not close normally, the next start asks how to go on: without the mod that was running, without any mod,
  or normally. Unless you start normally, that mod stays off until you switch it on in Settings > Mods.
- To start without any mod, hold Shift+C while Cubase starts.

## Limits

- Cubays runs on one Cubase build, Cubase Pro 16.0.10.208. After a Cubase update it stays inactive until a Cubays
  version supports the new build.
- A mod that hooks into Cubase or patches it, such as Cuantify or Currentern, cannot be unloaded while Cubase runs:
  updating, turning off or uninstalling it takes effect after a Cubase restart.
- Cubays' own pages and notices are in English or Simplified Chinese; with Cubase in another language they show in
  English. The setup wizard is in English only.
- In the popup menus that Cubays draws, the arrow keys and Enter do nothing: pick with the mouse. Esc closes the
  menu.
- A key you give a mod's command in Cubase's Key Commands dialog while that mod is off is kept beside its old key
  if you turn the mod on again without restarting Cubase. Remove the one you do not want in the same dialog.
- If your Windows account is not an administrator and you enter another account's password for the setup, the core
  goes into that account's `%APPDATA%` and does not start for you. Run the setup with
  `/DATADIR="C:\Users\<you>\AppData\Roaming\Cubays"`, also each time you update.

If one of these gets in your way, [open an issue](https://github.com/Cubays/cubays/issues). Fixes are welcome as a pull request; the [contribution guide](https://github.com/Cubays/cubays/blob/main/CONTRIBUTING.md) says what to send.

## Building from source

Needs Windows x64, Visual Studio 2022 (or the Build Tools) with the "Desktop development with C++" workload (MSVC x64,
Windows SDK 10.0.22621.0 or newer, CMake 3.21+) and git. Cubays must be built with MSVC x64: it shares Cubase's C++ ABI.

```
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

The VST 3 interface headers (Steinberg's [vst3_pluginterfaces](https://github.com/steinbergmedia/vst3_pluginterfaces),
MIT) are not in this repository. The first configure downloads them with git (pinned commit `4f547e8`, tag
`v3.8.1_build_84`) into `build\`, so it needs network access once. Offline: pass
`-DVST3_PLUGINTERFACES_DIR=<folder that contains pluginterfaces\>` for a copy you already have.

Output in `dist\`: `SharedComponents\Cubays.dll`, `runtime\CubaysCore.dll`, `runtime\ui\ui.dll`, and the licences. The
offline self-tests (`build\cubays-*-selftest.exe`) run with every build; a failed check fails the build.

To make the setup program from `dist\`, install [Inno Setup 6](https://jrsoftware.org/isinfo.php)
(`winget install JRSoftware.InnoSetup`) and run

```
powershell -ExecutionPolicy Bypass -File installer\build-installer.ps1
```

which writes `installer\out\Cubays-Setup-1.3.0-pre.11.exe`. See `installer\cubays.iss` for the setup's switches.

Layout: `loader\stub` (the component), `loader\src` (the core: symbol table, hooks, zones, canvas, mod host),
`loader\ui` (the Settings > Mods page), `sdk` (the mod SDK header), `cmake\CubaysMod.cmake` (shared build rule of
mods), `third_party` (MinHook and miniz, each with its licence), `installer`, `scripts`.

## License

Cubays is a non-profit open-source project.

- The core and the official mods: **GPLv3**, see [LICENSE](LICENSE), plus the additional permissions in
  [LICENSE-EXCEPTION](LICENSE-EXCEPTION): a mod that talks to Cubays only through the SDK is not a derivative work and
  may use any licence; using Cubays inside Steinberg Cubase is within the licence.
- The mod SDK (`sdk/`, the header `cubays.h`): **MIT**, see [sdk/LICENSE](sdk/LICENSE).
- MinHook and miniz in `third_party/`, and the VST 3 interface headers the build downloads, keep their own licences,
  listed in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) and installed with the binaries.

Changes: [CHANGELOG.md](CHANGELOG.md). Roadmap: [ROADMAP.md](ROADMAP.md). Both open with links to their 简体中文, 繁體中文 and 日本語 versions.
