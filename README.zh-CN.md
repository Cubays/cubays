# Cubays

[English](README.md) | 简体中文 | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md)

> 译自英文版 6164852，以英文版为准。

Steinberg Cubase 16 的 mod 加载器。一个小组件驻留在 Cubase 进程内；mod 是你放进去的文件夹或 `.zip` 文件，Cubase 启动时加载它们。mod 可以向下部区域、右侧区域和左侧区域添加标签页，向检查器添加分区，还能添加快捷键、设置页等，全部用 Cubase 自己的颜色和图标绘制。

**Cubays 1.2.1**，mod API 版本 4。它只在一个 Cubase 版本上运行，即 Cubase Pro 16.0.10.208；在其他任何版本上 Cubays 保持未启用，并弹出一个小提示，写明支持的版本和正在运行的版本。已在 16.0.10.208 上检查：符号解析、设置 > Mods、编辑历史、保存工程、Quick Controls，以及 Insert Rack、Terminal、VST History 和 Custom 这几个 mod。Cubays 1.2.0 整体已在 Cubase Pro 16.0.10.208 上手测。

> 与 Steinberg 无关联。需要一份正版授权的 Cubase；Cubays 从不接触 Cubase 的授权。破解、绕过或篡改 Cubase 授权的分支或 mod 不在此接受。
> Cubase 和 Steinberg 是 Steinberg Media Technologies GmbH 的商标。

- **不修改 Cubase 的文件。** Cubays 向 Steinberg *Shared Components* 文件夹添加一个组件（`Cubays.dll`），Cubase 从这个文件夹加载“Service”组件（Komplete Kontrol 和 WaveLab Exchange 也以同样方式加载）。删掉它，Cubase 就恢复原样。
- **热重载。** mod 从影子副本运行，所以替换 mod 的文件后约一秒就会重载，标签页也一起重载。在“设置 > Mods”中开关 mod 立即生效。
- **原生外观。** mod 用 Cubase 自己的颜色、字体和它的 *Steinberg Icons* 字体绘制，这些都在运行时从你安装的 Cubase 读取。Cubays 不附带任何属于 Cubase 的内容。
- **版本容错。** Cubase 的内部函数通过内置符号表（RVA + 字节特征）按名称解析；`%APPDATA%\Cubays\maps\` 中的映射文件可以为其他 Cubase 构建添加或覆盖条目。

## 安装

1. 从 [Releases](https://github.com/Cubays/cubays/releases) 页面下载 `Cubays-Setup-1.2.1.exe`。
2. 关闭 Cubase 并运行它。它需要管理员权限，因为组件会装进 `C:\Program Files\Common Files\Steinberg\Shared Components`。向导会显示许可协议，查找你的 Cubase 16 文件夹（并检查版本），然后安装；没有其他选项。
3. 启动 Cubase。**设置 > Mods**（位于“快捷键”下方）是 Cubays 的主页：在那里安装、开关和重载 mod。日志是 `%APPDATA%\Cubays\cubays.log`。

更新时，直接在旧版本上运行新版安装程序（需关闭 Cubase）。

### 卸载

**设置 > 应用 > 已安装的应用 > Cubays > 卸载**（或运行 `C:\Program Files\Cubays` 中的卸载程序）。必须先关闭 Cubase。它总会移除 `Cubays.dll` 组件和核心（`%APPDATA%\Cubays\runtime`），然后询问要**保留还是删除你的数据**（设置、已安装的 mod、日志、各工程的记录、Terminal 的浏览器数据）。静默卸载：`unins000.exe /VERYSILENT` 保留数据，加上 `/REMOVEDATA` 则一并删除。

有一样东西无法自动找到：对于使用了带工程数据的 mod 的工程，Cubays 会在工程文件夹里放一个小的 `Cubays` 文件夹。要清除它们，请在卸载前于 Cubase 中使用 **设置 > Mods > 清除所有项目的**；否则在不再需要时，手动删除工程里的 `Cubays` 文件夹。

## Cubays 把东西放在哪里

| 内容 | 位置 |
|---|---|
| Cubase 加载的组件 | `%CommonProgramFiles%\Steinberg\Shared Components\Cubays.dll`（即 `HKLM\SOFTWARE\Steinberg\Shared Components\Path` 指定的文件夹，只读取该值） |
| 核心、设置页、许可证 | `%APPDATA%\Cubays\runtime\`（`CubaysCore.dll`、`ui\ui.dll`、`licenses\`） |
| Mod | `%APPDATA%\Cubays\mods\<id>\` |
| 设置 | `%APPDATA%\Cubays\` 中的 `mods.json`（哪些 mod 开启、放在哪个区域）、`tabs.json`（标签页顺序）、`settings\<mod>.json`、`window-rects.json`、`keycommands.json`（Cubays 命令快捷键绑定的备份） |
| 日志 | `%APPDATA%\Cubays\cubays.log`（+ `cubays.prev.log`；组件启动失败时还有 `stub.log`） |
| 本机的各工程记录 | `%APPDATA%\Cubays\projects\<project id>\` |
| 热重载用的副本 | `%LOCALAPPDATA%\Cubays\shadow\`、`%LOCALAPPDATA%\Cubays\runtime\` |
| Terminal 的浏览器数据（仅在装了 Terminal mod 时） | `%LOCALAPPDATA%\Cubays\webview2\` |
| 随工程一起走的工程数据 | `<project folder>\Cubays\`（仅当某个 mod 存储共享数据时才创建） |
| 卸载程序 | `C:\Program Files\Cubays\` 以及*应用*中的条目 |

Cubays 不写入其他注册表值、计划任务、快捷方式或环境变量，也不修改 Cubase 自己的配置。你为 Cubays 命令设置的快捷键由 Cubase 自己保存在它的 `Key Commands.xml` 中。

## Mods

用 **设置 > Mods > 安装 .zip** 安装 mod，或把它的文件夹解压到 `%APPDATA%\Cubays\mods\`。官方 mod 各有自己的仓库和发布 `.zip`：

- [Cuantify](https://github.com/Cubays/cubays-cuantify)
- [Currentern](https://github.com/Cubays/cubays-currentern)
- [Custom](https://github.com/Cubays/cubays-custom)
- [Insert Rack](https://github.com/Cubays/cubays-insert-rack)
- [Terminal](https://github.com/Cubays/cubays-terminal)
- [VST History](https://github.com/Cubays/cubays-vst-history)

要自己写 mod，请阅读 [docs/MODS.md](docs/MODS.md)。最小的 mod 是一个导出 `CubaysModMain` 的 DLL 加一个 `mod.json`，基于 MIT 许可的头文件 `sdk/include/cubays/cubays.h` 编写。提案、PR 以及社区 mod 的规则见 [CONTRIBUTING.zh-CN.md](CONTRIBUTING.zh-CN.md)。

第一次写 mod？mod 模板中的[入门指南](https://github.com/Cubays/cubays-mod-template/blob/main/GETTING-STARTED.zh-CN.md)带你从模板开始，直到自己的 mod 在 Cubase 中加载。

## 从源码构建

需要 Windows x64、带“使用 C++ 的桌面开发”工作负载的 Visual Studio 2022（或 Build Tools）（MSVC x64、Windows SDK 10.0.22621.0 或更新版本、CMake 3.21+）以及 git。Cubays 必须用 MSVC x64 构建：它与 Cubase 共用 C++ ABI。

```
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

VST 3 接口头文件（Steinberg 的 [vst3_pluginterfaces](https://github.com/steinbergmedia/vst3_pluginterfaces)，MIT）不在本仓库中。首次配置时会用 git 把它们（固定提交 `4f547e8`，标签 `v3.8.1_build_84`）下载到 `build\`，所以需要联网一次。离线时：若你已有一份副本，传入 `-DVST3_PLUGINTERFACES_DIR=<folder that contains pluginterfaces\>`。

输出在 `dist\` 中：`SharedComponents\Cubays.dll`、`runtime\CubaysCore.dll`、`runtime\ui\ui.dll` 以及许可证。离线自测（`build\cubays-*-selftest.exe`）随每次构建运行；任何一项检查失败，构建就失败。

要从 `dist\` 制作安装程序，请安装 [Inno Setup 6](https://jrsoftware.org/isinfo.php)（`winget install JRSoftware.InnoSetup`）并运行

```
powershell -ExecutionPolicy Bypass -File installer\build-installer.ps1
```

它会写出 `installer\out\Cubays-Setup-1.2.1.exe`。安装程序的命令行开关见 `installer\cubays.iss`。

目录结构：`loader\stub`（组件）、`loader\src`（核心：符号表、钩子、区域、画布、mod 宿主）、`loader\ui`（设置 > Mods 页面）、`sdk`（mod SDK 头文件）、`cmake\CubaysMod.cmake`（mod 共用的构建规则）、`third_party`（MinHook 和 miniz，各附许可证）、`installer`、`scripts`。

## 许可证

Cubays 是一个非营利的开源项目。

- 核心和官方 mod：**GPLv3**，见 [LICENSE](LICENSE)，外加 [LICENSE-EXCEPTION](LICENSE-EXCEPTION) 中的附加许可：只通过 SDK 与 Cubays 交互的 mod 不属于衍生作品，可以使用任何许可证；在 Steinberg Cubase 内使用 Cubays 属于许可范围之内。
- mod SDK（`sdk/`，即头文件 `cubays.h`）：**MIT**，见 [sdk/LICENSE](sdk/LICENSE)。
- `third_party/` 中的 MinHook 和 miniz，以及构建时下载的 VST 3 接口头文件，保留各自的许可证，列在 [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) 中，并随二进制文件一起安装。

更新日志：[CHANGELOG.zh-CN.md](CHANGELOG.zh-CN.md)。路线图：[ROADMAP.zh-CN.md](ROADMAP.zh-CN.md)。
