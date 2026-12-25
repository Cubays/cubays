# Cubays

[English](README.md) | 简体中文 | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md)

> 译自英文版 51f16019，以英文版为准。

Steinberg Cubase 16 的 mod 加载器。一个小组件驻留在 Cubase 进程内；mod 是你放进去的文件夹或 `.zip` 文件，Cubase 启动时加载它们。mod 可以向下部区域、右侧区域和左侧区域添加标签页，向检查器添加分区，还能添加快捷键、设置页等，全部用 Cubase 自己的颜色和图标绘制。

> **预发布版本。** 稳定版是 [1.2.1](https://github.com/Cubays/cubays/releases/latest)。这个版本用来试用 1.3.0 将带来的内容，配合 [Cunductor](https://github.com/Cubays/cubays-cunductor) 使用，仍可能改动。1.3.0 发布时 Cubays 会通知你，出了新的预发布版本则不会：请看 [Releases](https://github.com/Cubays/cubays/releases) 页面。要退回去，先卸载 Cunductor，再用 1.2.1 的安装程序覆盖安装。

**Cubays 1.3.0-pre.11**，mod API 版本 4。它只在一个 Cubase 版本上运行，即 Cubase Pro 16.0.10.208；在其他任何版本上 Cubays 保持未启用，并弹出一个小提示，写明支持的版本和正在运行的版本。已在 16.0.10.208 上检查：符号解析、设置 > Mods、编辑历史、保存工程、Quick Controls，以及 Insert Rack、Terminal、VST History 和 Custom 这几个 mod。Cubays 1.2.0 整体已在 Cubase Pro 16.0.10.208 上手测。

> 与 Steinberg 无关联。需要一份正版授权的 Cubase；Cubays 从不接触 Cubase 的授权。破解、绕过或篡改 Cubase 授权的分支或 mod 不在此接受。
> Cubase 和 Steinberg 是 Steinberg Media Technologies GmbH 的商标。

- **不修改 Cubase 的文件。** Cubays 向 Steinberg *Shared Components* 文件夹添加一个组件（`Cubays.dll`），Cubase 从这个文件夹加载“Service”组件（Komplete Kontrol 和 WaveLab Exchange 也以同样方式加载）。删掉它，Cubase 就恢复原样。
- **热重载。** mod 从影子副本运行，所以替换 mod 的文件后约一秒就会重载，标签页也一起重载。在“设置 > Mods”中开关 mod 立即生效。对 Cubase 挂钩的 mod 要重启 Cubase 才能重载或关闭（见“限制”）。
- **原生外观。** mod 用 Cubase 自己的颜色、字体和它的 *Steinberg Icons* 字体绘制，这些都在运行时从你安装的 Cubase 读取。Cubays 不附带任何属于 Cubase 的内容。
- **版本容错。** Cubase 的内部函数通过内置符号表（RVA + 字节特征）按名称解析；`%APPDATA%\Cubays\maps\` 中的映射文件可以为其他 Cubase 构建添加或覆盖条目。

## 安装

1. 从 [Releases](https://github.com/Cubays/cubays/releases) 页面下载 `Cubays-Setup-1.3.0-pre.11.exe`。要核对下载的文件，在 PowerShell 中运行 `Get-FileHash .\Cubays-Setup-1.3.0-pre.11.exe`，把结果和该页面上同名的 `.sha256` 文件比较（不区分大小写）。
2. 关闭 Cubase 并运行它。安装程序没有数字签名，第一次运行时 Windows 可能提示“Windows 已保护你的电脑”：校验值一致的话，点击 **更多信息**，再点击 **仍要运行**。它需要管理员权限，因为组件会装进 `C:\Program Files\Common Files\Steinberg\Shared Components`。向导会显示许可协议，查找你的 Cubase 16 文件夹（并检查版本），然后安装；没有其他选项。
3. 启动 Cubase。**设置 > Mods**（位于“快捷键”下方）是 Cubays 的主页：在那里安装、开关和重载 mod。日志是 `%APPDATA%\Cubays\cubays.log`。

更新时，直接在旧版本上运行新版安装程序（需关闭 Cubase）。

### 自动更新

Cubays 到 GitHub 查看它自己和各个 mod 的新版本，默认每天一次，在 Cubase 启动后不久进行。**设置 > Mods** 里的 **检查更新** 立即检查。相关设置也在那里的 **Cubays** 一节：

- **自动更新**：关闭、仅通知（默认）或自动安装。自动安装在后台下载新版 mod，下次启动 Cubase 时、任何 mod 加载之前安装。Cubays 本身只通知：它的安装程序需要管理员权限，并要关闭 Cubase。
- **自动安装哪些**：最新版本，或仅修复版本（如 1.2.0 到 1.2.1；新的次版本或主版本只通知）。
- **检查频率**：每次启动、每天或每周。
- **下载镜像**：最多八个 `https://` 网址前缀，用空格分隔；默认没有。下载时依次尝试“前缀 + 原 GitHub 地址”，最后直连 GitHub。发布信息和校验文件先从 GitHub 取，GitHub 连不上时才走镜像；这时镜像提供的内容（包括校验文件）只能信任镜像本身。请只填可信的地址。

每个 mod 还有自己的 **自动更新** 开关。手动降级会关闭它。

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
- [Cunductor](https://github.com/Cubays/cubays-cunductor)
- [Currentern](https://github.com/Cubays/cubays-currentern)
- [Custom](https://github.com/Cubays/cubays-custom)
- [Insert Rack](https://github.com/Cubays/cubays-insert-rack)
- [Terminal](https://github.com/Cubays/cubays-terminal)
- [VST History](https://github.com/Cubays/cubays-vst-history)

要自己写 mod，请阅读 [docs/MODS.md](docs/MODS.md)。最小的 mod 是一个导出 `CubaysModMain` 的 DLL 加一个 `mod.json`，基于 MIT 许可的头文件 `sdk/include/cubays/cubays.h` 编写。提案、PR 以及社区 mod 的规则见 [CONTRIBUTING.zh-CN.md](CONTRIBUTING.zh-CN.md)。

第一次写 mod？mod 模板中的[入门指南](https://github.com/Cubays/cubays-mod-template/blob/main/GETTING-STARTED.zh-CN.md)带你从模板开始，直到自己的 mod 在 Cubase 中加载。

### 崩溃之后

- 崩溃的 mod 会被停止，Cubase 照常运行，原因显示在“设置 > Mods”里。如果这个 mod 挂钩或修补了 Cubase，Cubase 会进入不稳定状态：保存会另存为项目的新版本。请保存，然后重启 Cubase。
- 出错之后，提示里的 **重启** 按钮会先询问是否保存项目副本（在项目旁边另存为新版本）。
- 如果 Cubase 没有正常关闭，下次启动时会询问如何启动：不带当时正在运行的 mod、不带任何 mod，或正常启动。除非选择正常启动，否则那个 mod 保持关闭，直到你在“设置 > Mods”里打开它。
- 要不带任何 mod 启动，在 Cubase 启动时按住 Shift+C。

## 限制

- Cubays 只在一个 Cubase 版本上运行，即 Cubase Pro 16.0.10.208。Cubase 更新后它保持未启用，直到有支持新版本的 Cubays。
- 对 Cubase 挂钩或打补丁的 mod（例如 Cuantify、Currentern）无法在 Cubase 运行时卸下：更新、关闭或卸载它，要重启 Cubase 后才生效。
- Cubays 自己的页面和提示只有英文和简体中文；Cubase 使用其他语言时显示英文。安装向导只有英文。
- 在 Cubays 自己绘制的弹出菜单里，方向键和 Enter 不起作用，请用鼠标选择；Esc 关闭菜单。
- 某个 mod 关闭期间，在 Cubase 的快捷键对话框里给它的命令指定按键，然后不重启 Cubase 就重新打开该 mod，这个按键会和原来的按键同时保留。在同一对话框里删掉不要的那个。
- 如果你的 Windows 账户不是管理员，运行安装程序时输入了另一个账户的密码，核心会装进那个账户的 `%APPDATA%`，在你的账户下不会启动。请用 `/DATADIR="C:\Users\<你>\AppData\Roaming\Cubays"` 运行安装程序，每次更新时也一样。

如果其中哪一项影响了你的使用，请[提交 issue](https://github.com/Cubays/cubays/issues)。也欢迎以 pull request 的形式修复；需要提交什么，见[贡献指南](https://github.com/Cubays/cubays/blob/main/CONTRIBUTING.zh-CN.md)。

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

它会写出 `installer\out\Cubays-Setup-1.3.0-pre.11.exe`。安装程序的命令行开关见 `installer\cubays.iss`。

目录结构：`loader\stub`（组件）、`loader\src`（核心：符号表、钩子、区域、画布、mod 宿主）、`loader\ui`（设置 > Mods 页面）、`sdk`（mod SDK 头文件）、`cmake\CubaysMod.cmake`（mod 共用的构建规则）、`third_party`（MinHook 和 miniz，各附许可证）、`installer`、`scripts`。

## 许可证

Cubays 是一个非营利的开源项目。

- 核心和官方 mod：**GPLv3**，见 [LICENSE](LICENSE)，外加 [LICENSE-EXCEPTION](LICENSE-EXCEPTION) 中的附加许可：只通过 SDK 与 Cubays 交互的 mod 不属于衍生作品，可以使用任何许可证；在 Steinberg Cubase 内使用 Cubays 属于许可范围之内。
- mod SDK（`sdk/`，即头文件 `cubays.h`）：**MIT**，见 [sdk/LICENSE](sdk/LICENSE)。
- `third_party/` 中的 MinHook 和 miniz，以及构建时下载的 VST 3 接口头文件，保留各自的许可证，列在 [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) 中，并随二进制文件一起安装。

更新日志：[CHANGELOG.zh-CN.md](CHANGELOG.zh-CN.md)。路线图：[ROADMAP.zh-CN.md](ROADMAP.zh-CN.md)。
