# cubays-preview.exe

Standalone Direct2D/DirectWrite offline renderer and live-reload preview window for Cubays mod canvases.
Uses the exact `canvas.cpp` and `style.cpp` code from `CubaysCore`, driven by a scene JSON instead of Cubase.

## Build

`cubays-preview.exe` is built together with the core, from a clone of
[Cubays/cubays](https://github.com/Cubays/cubays). Needs the same tools as the core (Windows x64, Visual Studio 2022 or its
Build Tools with the C++ workload, CMake, git; see *Building from source* in the main README):

```powershell
git clone https://github.com/Cubays/cubays
cd cubays
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1
```

Output binary: `build\cubays-preview.exe` (it is not part of the installer).

## Point a scene at your mod

A scene names the mod it draws with `"mod"`: the **mod folder**, the one with `mod.json` and the mod's DLL (what a mod's
own build stages as `dist\<id>`). Build your mod first, then put the folder in the scene. A mod from a public mod repository
works the same way. The bundled scenes use [Insert Rack](https://github.com/Cubays/cubays-insert-rack) and expect it cloned
and built next to this repository:

```powershell
cd ..
git clone https://github.com/Cubays/cubays-insert-rack
cd cubays-insert-rack
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=RelWithDebInfo     # in an x64 Native Tools prompt
cmake --build build                                                              # stages dist\insert-rack
```

Their `"mod"` is `../../../../cubays-insert-rack/dist/insert-rack`, relative to the scene file; change it for a mod that lives
elsewhere. Then:

```powershell
cd ..\cubays
build\cubays-preview.exe tools\preview\scenes\insert-rack-delay.json --out preview-out
```

and open `preview-out\<shot>.png`. For your own mod, copy a scene, set `"mod"` to your mod folder and list what the canvas
should show (the tracks, inserts and settings your mod reads, see the schema below).

## Cubase installation

The tool draws with Cubase's own look and reads it from an installed Cubase: the skin from `<cubaseDir>\Skins\skin.srf` and
the icon font from `<cubaseDir>\Fonts\Steinberg Icons.ttf`. Nothing of Cubase is in this repository or copied by the build.
Set `"cubaseDir"` in the scene to your Cubase folder (the bundled scenes use `C:/Program Files/Steinberg/Cubase 16`).

## Usage

```text
cubays-preview.exe <scene.json> [--out <dir>] [--window]
```

- **Shot mode (default)**: runs `script` (or a single `"default"` shot when omitted or empty) on a hidden window,
  delivers mouse/key steps directly to `CuCanvasClass` callbacks with explicit modifiers, and writes `<dir>/<shot>.png`
  plus `<dir>/manifest.json`. Default `--out` is `preview-out`.
- **Window mode (`--window`)**: opens an interactive top-level window with real mouse/keyboard input, polls the scene
  JSON and mod DLL every ~1 s for live reload (sending `CU_EVENT_INSERTS_CHANGED` after a scene reload), and writes
  `shot-NNN.png` into `--out` on `F12`.

## Scene JSON Schema

```json
{
  "cubaseDir": "C:/Program Files/Steinberg/Cubase 16",
  "mod": "../../../../cubays-insert-rack/dist/insert-rack",
  "zone": "lower",
  "projectDir": "D:/Music/Demo Project",
  "canvas": { "w": 1000, "h": 350, "scale": 1.0 },
  "language": "en",
  "colors": { "panel": "#1B1C1D" },
  "settings": { "cardWidth": "300" },
  "track": {
    "name": "Lead Vocal",
    "slots": 16,
    "inserts": [
      {
        "slot": 0,
        "name": "StereoDelay",
        "active": true,
        "bypassed": false,
        "editorShown": false,
        "params": [
          {
            "id": 1,
            "title": "Left Delay",
            "shortTitle": "L Dly",
            "units": "ms",
            "stepCount": 0,
            "default": 0.25,
            "flags": 0,
            "value": 0.375,
            "display": "250.0"
          }
        ]
      }
    ]
  },
  "script": [
    { "shot": "before" },
    { "move": [18, 86] },
    { "down": [18, 86], "button": "left" },
    { "move": [18, 46] },
    { "up": [18, 46] },
    { "shot": "after" }
  ]
}
```

- Relative `mod`, `cubaseDir`, and `projectDir` paths resolve against the scene JSON file's directory.
- `"zone"`: `"lower"` (default; default canvas `1000 x 350` DIPs) or `"right"` (default canvas `225 x 800` DIPs; also accepted inside `"canvas"`). Set `"canvas": { "w": 225, "h": 800 }` or `{ "w": 385, "h": 800 }` to test Right Zone narrow and full-text widths; `H->canvasZone(c)` reports `CU_ZONE_RIGHT`.
- Script actions: `shot`, `move`, `down`, `up`, `double`, `wheel` (`dx`, `dy`), `leave`, `key` (`mods`: `shift`/`ctrl`/`alt`), `wait` (ms).

## Limits

- **DPI scaling (`canvas.scale`)**: Windows binds `GetDpiForWindow` to the monitor the window occupies and provides no API to force an arbitrary per-HWND DPI. The tool picks a monitor matching `round(scale * 96)` DPI if present; otherwise it renders at the monitor's actual DPI and records the actual scale in `manifest.json`.
- **Fonts & language**: `style.cpp` evaluates `style::font()` once per process, so switching `language` on live reload updates `uiLanguage()` strings but keeps the initial skin font table.
- **Cubase UI**: only the mod canvas is drawn (no Lower Zone frame or native plug-in selector popup).
- **Popups (`cubays.exp.popup` v1)**: `PreviewHost` serves `cubays.exp.popup` v1 backed by `cucu::Canvas::attachPopup` over the preview window's mock `CuView`. Any shown popups during a `shot` are saved alongside it as `<shot>-popup-<i>.png` (existing 0-popup scenes are unchanged).
