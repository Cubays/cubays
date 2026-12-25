# Cubays

[English](README.md) | [简体中文](README.zh-CN.md) | 繁體中文 | [日本語](README.ja.md)

> 譯自英文版 51f16019，以英文版為準。

Steinberg Cubase 16 的 mod 載入器。一個小元件常駐在 Cubase 的處理程序內；mod 是你放進去的資料夾或 `.zip` 檔案，Cubase 啟動時會載入它們。mod 可以在下部區域、右側區域和左側區域加入分頁，在檢查器加入區段，還能加入快速鍵、設定頁面等等，全部以 Cubase 自己的顏色和圖示繪製。

> **預先發行版本。** 穩定版是 [1.2.1](https://github.com/Cubays/cubays/releases/latest)。這個版本用來試用 1.3.0 將帶來的內容，搭配 [Cunductor](https://github.com/Cubays/cubays-cunductor) 使用，仍可能變更。1.3.0 發布時 Cubays 會通知你，有新的預先發行版本則不會：請看 [Releases](https://github.com/Cubays/cubays/releases) 頁面。要退回去，先解除安裝 Cunductor，再用 1.2.1 的安裝程式覆蓋安裝。

**Cubays 1.3.0-pre.11**，mod API 版本 4。它只在一個 Cubase 版本上執行，即 Cubase Pro 16.0.10.208；在其他任何版本上 Cubays 會維持未啟用，並跳出一個小提示，寫明支援的版本和正在執行的版本。已在 16.0.10.208 上檢查：符號解析、設定 > Mods、編輯歷程、儲存專案、Quick Controls，以及 Insert Rack、Terminal、VST History 和 Custom 這幾個 mod。Cubays 1.2.0 整體已在 Cubase Pro 16.0.10.208 上手動測試。

> 與 Steinberg 無關聯。需要一份正版授權的 Cubase；Cubays 絕不碰觸 Cubase 的授權機制。破解、繞過或竄改 Cubase 授權機制的分支或 mod，在此一概不接受。
> Cubase 和 Steinberg 是 Steinberg Media Technologies GmbH 的商標。

- **不修改 Cubase 的檔案。** Cubays 在 Steinberg *Shared Components* 資料夾中加入一個元件（`Cubays.dll`），Cubase 會從這個資料夾載入「Service」元件（Komplete Kontrol 和 WaveLab Exchange 也以同樣方式載入）。刪除它，Cubase 就回復原狀。
- **熱重載。** mod 從影子副本執行，因此替換 mod 的檔案後約一秒就會重新載入，分頁也一併重載。在「設置 > Mods」中啟用或停用 mod 會立即生效。掛鉤 Cubase 的 mod 要重新啟動 Cubase 才能重新載入或停用（見「限制」）。
- **原生外觀。** mod 以 Cubase 自己的顏色、字型及其 *Steinberg Icons* 字型繪製，這些都在執行階段從你安裝的 Cubase 讀取。Cubays 不隨附任何屬於 Cubase 的內容。
- **版本容錯。** Cubase 的內部函式透過內建符號表（RVA + 位元組特徵）依名稱解析；`%APPDATA%\Cubays\maps\` 中的對應檔可以為其他 Cubase 組建加入或覆寫項目。

## 安裝

1. 從 [Releases](https://github.com/Cubays/cubays/releases) 頁面下載 `Cubays-Setup-1.3.0-pre.11.exe`。要核對下載的檔案，在 PowerShell 中執行 `Get-FileHash .\Cubays-Setup-1.3.0-pre.11.exe`，把結果和該頁面上同名的 `.sha256` 檔案比較（不分大小寫）。
2. 關閉 Cubase 後執行它。安裝程式沒有數位簽章，第一次執行時 Windows 可能提示「Windows 已保護您的電腦」：校驗值一致的話，按一下 **其他資訊**，再按一下 **仍要執行**。它需要系統管理員權限，因為元件會安裝到 `C:\Program Files\Common Files\Steinberg\Shared Components`。安裝精靈會顯示授權條款、尋找你的 Cubase 16 資料夾（並檢查版本），然後安裝；沒有其他選項。
3. 啟動 Cubase。**設置 > Mods**（位於「快捷鍵」下方）是 Cubays 的主頁：在那裡安裝、切換和重新載入 mod。記錄檔是 `%APPDATA%\Cubays\cubays.log`。

要更新時，直接在舊版上執行較新的安裝程式（需關閉 Cubase）。

### 自動更新

Cubays 到 GitHub 查看它自己和各個 mod 的新版本，預設每天一次，在 Cubase 啟動後不久進行。**設置 > Mods** 裡的 **檢查更新** 會立即檢查。相關設定也在那裡的 **Cubays** 一節：

- **自動更新**：關閉、僅通知（預設）或自動安裝。自動安裝在背景下載新版 mod，下次啟動 Cubase 時、任何 mod 載入之前安裝。Cubays 本身只通知：它的安裝程式需要系統管理員權限，並要關閉 Cubase。
- **自動安裝哪些**：最新版本，或僅修復版本（如 1.2.0 到 1.2.1；新的次版本或主版本只通知）。
- **檢查頻率**：每次啟動、每天或每週。
- **下載鏡像**：最多八個 `https://` 網址前綴，以空格分隔；預設沒有。下載時依序嘗試「前綴 + 原 GitHub 位址」，最後直接連 GitHub。發行資訊和校驗檔先從 GitHub 取得，GitHub 連不上時才走鏡像；這時鏡像提供的內容（包括校驗檔）只能信任鏡像本身。請只填可信的位址。

每個 mod 還有自己的 **自動更新** 開關。手動降級會關閉它。

### 解除安裝

**設定 > 應用程式 > 已安裝的應用程式 > Cubays > 解除安裝**（或執行 `C:\Program Files\Cubays` 中的解除安裝程式）。必須先關閉 Cubase。它一律會移除 `Cubays.dll` 元件和核心（`%APPDATA%\Cubays\runtime`），然後詢問要**保留還是移除你的資料**（設定、已安裝的 mod、記錄檔、各專案的記錄、Terminal 的瀏覽器資料）。無訊息模式：`unins000.exe /VERYSILENT` 會保留資料，加上 `/REMOVEDATA` 則一併移除。

有一樣東西無法自動找到：對於使用了含專案資料之 mod 的專案，Cubays 會在專案資料夾內保留一個小小的 `Cubays` 資料夾。要清除它們，請在解除安裝前於 Cubase 中使用 **設置 > Mods > 清除所有項目的**；否則在不再需要時，手動刪除專案中的 `Cubays` 資料夾。

## Cubays 把東西放在哪裡

| 內容 | 位置 |
|---|---|
| Cubase 載入的元件 | `%CommonProgramFiles%\Steinberg\Shared Components\Cubays.dll`（即 `HKLM\SOFTWARE\Steinberg\Shared Components\Path` 所指定的資料夾，僅讀取該值） |
| 核心、設定頁面、授權條款 | `%APPDATA%\Cubays\runtime\`（`CubaysCore.dll`、`ui\ui.dll`、`licenses\`） |
| Mod | `%APPDATA%\Cubays\mods\<id>\` |
| 設定 | `%APPDATA%\Cubays\` 中的 `mods.json`（哪些 mod 已啟用、位於哪個區域）、`tabs.json`（分頁順序）、`settings\<mod>.json`、`window-rects.json`、`keycommands.json`（Cubays 命令快速鍵綁定的備份） |
| 記錄檔 | `%APPDATA%\Cubays\cubays.log`（+ `cubays.prev.log`；元件啟動失敗時還有 `stub.log`） |
| 本機的各專案記錄 | `%APPDATA%\Cubays\projects\<project id>\` |
| 熱重載用的副本 | `%LOCALAPPDATA%\Cubays\shadow\`、`%LOCALAPPDATA%\Cubays\runtime\` |
| Terminal 的瀏覽器資料（僅限安裝了 Terminal mod 時） | `%LOCALAPPDATA%\Cubays\webview2\` |
| 隨專案一起移動的專案資料 | `<project folder>\Cubays\`（僅在某個 mod 儲存共用資料時才會建立） |
| 解除安裝程式 | `C:\Program Files\Cubays\` 及*應用程式*中的項目 |

Cubays 不會寫入其他登錄值、排程工作、捷徑或環境變數，也不會修改 Cubase 本身的設定。你為 Cubays 命令指定的快速鍵，由 Cubase 自己儲存在它的 `Key Commands.xml` 中。

## Mods

以 **設置 > Mods > 安裝 .zip** 安裝 mod，或將其資料夾解壓縮到 `%APPDATA%\Cubays\mods\`。官方 mod 各有自己的儲存庫和發行版 `.zip`：

- [Cuantify](https://github.com/Cubays/cubays-cuantify)
- [Cunductor](https://github.com/Cubays/cubays-cunductor)
- [Currentern](https://github.com/Cubays/cubays-currentern)
- [Custom](https://github.com/Cubays/cubays-custom)
- [Insert Rack](https://github.com/Cubays/cubays-insert-rack)
- [Terminal](https://github.com/Cubays/cubays-terminal)
- [VST History](https://github.com/Cubays/cubays-vst-history)

若要自己撰寫 mod，請閱讀 [docs/MODS.md](docs/MODS.md)。最小的 mod 是一個匯出 `CubaysModMain` 的 DLL 加上一個 `mod.json`，依據 MIT 授權的標頭檔 `sdk/include/cubays/cubays.h` 撰寫。提案、PR 與社群 mod 的規則請見 [CONTRIBUTING.zh-TW.md](CONTRIBUTING.zh-TW.md)。

第一次撰寫 mod？mod 範本中的[入門指南](https://github.com/Cubays/cubays-mod-template/blob/main/GETTING-STARTED.zh-TW.md)帶你從範本開始，直到自己的 mod 在 Cubase 中載入。

### 當機之後

- 當掉的 mod 會被停止，Cubase 照常執行，原因顯示在「設置 > Mods」裡。如果這個 mod 掛鉤或修補了 Cubase，Cubase 會進入不穩定狀態：儲存會另存為專案的新版本。請儲存，然後重新啟動 Cubase。
- 出錯之後，提示裡的 **重啟** 按鈕會先詢問是否儲存專案副本（在專案旁邊另存為新版本）。
- 如果 Cubase 沒有正常關閉，下次啟動時會詢問如何啟動：不帶當時正在執行的 mod、不帶任何 mod，或正常啟動。除非選擇正常啟動，否則那個 mod 保持停用，直到你在「設置 > Mods」裡啟用它。
- 要不帶任何 mod 啟動，在 Cubase 啟動時按住 Shift+C。

## 限制

- Cubays 只在一個 Cubase 版本上執行，即 Cubase Pro 16.0.10.208。Cubase 更新後它會維持未啟用，直到有支援新版本的 Cubays。
- 掛鉤或修補 Cubase 的 mod（例如 Cuantify、Currentern）無法在 Cubase 執行中卸下：更新、停用或解除安裝它，要重新啟動 Cubase 後才生效。
- Cubays 本身的頁面和提示只有英文和簡體中文；Cubase 使用其他語言時顯示英文。安裝精靈只有英文。
- 在 Cubays 自行繪製的彈出選單中，方向鍵和 Enter 沒有作用，請用滑鼠選取；Esc 會關閉選單。
- 某個 mod 停用期間，在 Cubase 的快速鍵命令對話方塊中為它的命令指定按鍵，之後不重新啟動 Cubase 就再次啟用該 mod，這個按鍵會和原本的按鍵同時保留。請在同一對話方塊中移除不要的那一個。
- 如果你的 Windows 帳戶不是系統管理員，執行安裝程式時輸入了另一個帳戶的密碼，核心會安裝到那個帳戶的 `%APPDATA%`，在你的帳戶下不會啟動。請以 `/DATADIR="C:\Users\<你>\AppData\Roaming\Cubays"` 執行安裝程式，每次更新時也一樣。

如果其中哪一項影響了你的使用，請[提交 issue](https://github.com/Cubays/cubays/issues)。也歡迎以 pull request 的形式修復；需要提交什麼，見[貢獻指南](https://github.com/Cubays/cubays/blob/main/CONTRIBUTING.zh-TW.md)。

## 從原始碼建置

需要 Windows x64、安裝了「使用 C++ 的桌面開發」工作負載的 Visual Studio 2022（或 Build Tools）（MSVC x64、Windows SDK 10.0.22621.0 或更新版本、CMake 3.21+）以及 git。Cubays 必須以 MSVC x64 建置：它與 Cubase 共用 C++ ABI。

```
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

VST 3 介面標頭檔（Steinberg 的 [vst3_pluginterfaces](https://github.com/steinbergmedia/vst3_pluginterfaces)，MIT）不在此儲存庫中。第一次設定時會用 git 將它們（固定於提交 `4f547e8`，標籤 `v3.8.1_build_84`）下載到 `build\`，因此需要連網一次。離線時：若你已有一份副本，請傳入 `-DVST3_PLUGINTERFACES_DIR=<folder that contains pluginterfaces\>`。

輸出位於 `dist\`：`SharedComponents\Cubays.dll`、`runtime\CubaysCore.dll`、`runtime\ui\ui.dll` 以及授權條款。離線自我測試（`build\cubays-*-selftest.exe`）會隨每次建置執行；任何一項檢查失敗，建置就會失敗。

要從 `dist\` 製作安裝程式，請安裝 [Inno Setup 6](https://jrsoftware.org/isinfo.php)（`winget install JRSoftware.InnoSetup`）並執行

```
powershell -ExecutionPolicy Bypass -File installer\build-installer.ps1
```

它會產生 `installer\out\Cubays-Setup-1.3.0-pre.11.exe`。安裝程式的命令列參數請見 `installer\cubays.iss`。

目錄配置：`loader\stub`（元件）、`loader\src`（核心：符號表、掛鉤、區域、畫布、mod 主機）、`loader\ui`（設置 > Mods 頁面）、`sdk`（mod SDK 標頭檔）、`cmake\CubaysMod.cmake`（mod 共用的建置規則）、`third_party`（MinHook 和 miniz，各附授權條款）、`installer`、`scripts`。

## 授權

Cubays 是一個非營利的開放原始碼專案。

- 核心與官方 mod：**GPLv3**，見 [LICENSE](LICENSE)，另加 [LICENSE-EXCEPTION](LICENSE-EXCEPTION) 中的額外許可：僅透過 SDK 與 Cubays 溝通的 mod 不屬於衍生著作，可以使用任何授權；在 Steinberg Cubase 內使用 Cubays 屬於授權範圍之內。
- mod SDK（`sdk/`，即標頭檔 `cubays.h`）：**MIT**，見 [sdk/LICENSE](sdk/LICENSE)。
- `third_party/` 中的 MinHook 和 miniz，以及建置時下載的 VST 3 介面標頭檔，保留各自的授權，列於 [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)，並隨二進位檔一起安裝。

變更記錄：[CHANGELOG.zh-TW.md](CHANGELOG.zh-TW.md)。路線圖：[ROADMAP.zh-TW.md](ROADMAP.zh-TW.md)。
