[English](CHANGELOG.md) | [简体中文](CHANGELOG.zh-CN.md) | 繁體中文 | [日本語](CHANGELOG.ja.md)

# 變更記錄

## 1.2.1 - 2026-12-20

### 變更
- 給 mod 作者的入門指南移入 mod 範本，並重新整理 mod 作者指南（MODS.md）
- 更新路線圖：Cunductor（讓 AI 助理透過 MCP 使用 Cubase）現已進入 1.3.0 的開發，Cunity（或另一個想法）順延至 1.4.0

### 新增
- 新增 `cubays-preview`：給 mod 作者的工具，不需要 Cubase 就能畫出 mod 的畫布，輸出為圖片，或在即時視窗中隨你建置 mod 而更新；可從公開儲存庫（`tools/preview`）建置

## 1.2.0 - 2026-12-19

### 變更
- **不相容：** 不再支援 Cubase 16.0.5：請把 Cubase 更新到 16.0.10；若仍使用 Cubase 16.0.5，請繼續使用 Cubays 1.0
- 已關閉、不適用於目前執行的 Cubase 組建或已解除安裝的 mod，從下次啟動起不再列在 Cubase 的 Key Commands 頁面中；它的快速鍵指定會保留，mod 重新開啟後即恢復（包括在 Cubase 執行時關閉、之後重新啟動多次才重新開啟的 mod）；若期間該按鍵被指定給其他命令而無法恢復，會有提示告知
- 解除安裝保留了快速鍵指定的 mod 時，會像詢問它的設定那樣詢問是否一併刪除（預設為保留；只有在 mod 的檔案真正刪除時才會刪除）
- 「Notify only」的更新提示改為顯示 30 秒（原為 5 秒）

### 新增
- 支援 Cubase 16.0.10（16.0.10.208），這是此版本唯一執行的 Cubase 組建；在其他任何組建上，Cubays 都會維持未啟用
- 因 Cubase 是其他組建而使 Cubays 未啟用時，每次啟動 Cubase 會在右下角顯示一次小提示：寫明支援的組建和正在執行的組建，需按右上角的叉才會關閉
- 在 Settings > Mods 和 Mods 分頁中，為每個顯示設定的 mod 以及 Cubays 區段新增「Restore Defaults」：先詢問（預設按鈕為「Cancel」），再把那裡顯示的設定改回預設值；正在執行的 mod 會立即跟上，處於預設值的設定之後也會隨預設值的變更而變更；mod 自己記住的內容（視窗大小、分隔線）、快速鍵命令和專案資料不受影響；所有設定都是預設值時，按鈕會換成一行說明
- 新增實驗性核心服務 `cubays.exp.plugins`（`cubays/service_plugins.h`）和 `cubays.exp.mixer_history`（`cubays/service_mixer_history.h`）：mod 可以列出外掛程式、讀取並還原其 VST3 狀態，也可以參與 MixConsole History，而不必接觸 Cubase 內部；這兩項服務只在符號表已驗證的 Cubase 組建上提供
- 新增實驗性核心服務 `cubays.exp.color`、`cubays.exp.color_popup` 和 `cubays.exp.skin`（`cubays/service_color.h`、`cubays/service_color_popup.h`、`cubays/service_skin.h`）供 mod 使用：專案色彩組合、軌道顏色、附即時預覽的 Cubase 顏色彈出視窗、原生色彩選擇器，以及介面外觀數值／視窗輔助功能，mod 不必再自行接觸 Cubase 內部（內部變更，使用者不會看到任何差異）

### 修正
- 防毒軟體或搜尋索引服務短暫開啟 mod 的新檔案時，安裝、更新或解除安裝 mod 不再偶爾失敗

## 1.0.0 - 2026-12-18

### 新增
- 在 Settings > Mods 新增「Check for updates」：前往 GitHub 檢查 Cubays 以及每個寫明儲存庫的 mod 是否有新版本，並在頁面上顯示結果
- Cubase 啟動約 20 秒後自動檢查更新，安全模式下不檢查，結果會在右下角顯示幾秒；可在 Settings > Mods > Cubays 設為 Off、Notify only（預設）或 Install，並選擇執行頻率（每次啟動、每天或每週）
- 為自動更新新增 Install 模式：新的 mod 版本在背景下載、檢查，並在下次啟動 Cubase 時、任何 mod 載入之前安裝；Cubays 本身永遠只會通知；「Fixes only」目標只安裝目前主版本.次版本內的修補版本，對更新的次版本或主版本只通知；執行期間，右下角會彈出「Installing update for」該 mod 的視窗，顯示進度，並有一個 Cancel 按鈕，可停止安裝並讓已安裝的版本維持不變；解壓縮到一半被中斷的更新（Cubase 關閉、當機）會在下次啟動時捨棄，絕不會取代正常運作的 mod
- 在 Settings > Mods 為每個 mod 新增「Auto update」開關，預設為開：關閉後，該 mod 只會收到新版本的通知；安裝 mod 的舊版本時會自動把它關閉，以免下次自動安裝又換回新版本
- 在 Settings > Mods 為每個 mod 和 Cubays 新增「Choose version」：列出儲存庫已發布的版本，並安裝你選擇的版本；安裝較舊的版本前需先確認，確認視窗會提醒新版本儲存的設定可能無法被讀懂；需要更新版 Cubays 的版本會顯示為停用
- 在 Settings > Mods > Cubays 新增「Download mirrors」：填入網址前綴（預設為無），下載會先依序嘗試這些鏡像，最後才連到 GitHub 本身，而發布資訊和校驗碼則優先取自 GitHub；設定說明中寫明，在 GitHub 無法連線時，只能信任鏡像所提供的內容；鏡像提供的發布資訊只用於該次檢查，絕不保留，下載位址則只接受 GitHub 自己的主機
- 為有新版本的 mod 或 Cubays 新增「Install Update」：下載該發行版，依已發布的 sha256 檢查後安裝；你關閉過的 mod 仍維持關閉，Cubays 則會啟動它的安裝程式，並請你先關閉 Cubase
- 在 Settings > Mods 為每個 mod 和 Cubays 新增「Changelog」：依 Cubase 的語言顯示每個版本的變更內容，有可用更新時，新版本排在最上方並標示為尚未安裝
- 拒絕安裝 `mod.json` 中 `minCubays` 高於目前 Cubays 的 mod zip，並說明涉及的版本
- 讓 mod 依名稱和版本向核心索取服務（`host->service`，每項服務在 `cubays/` 中各有一個標頭檔），因此為 mod 提供新的 Cubase 功能時，不再需要在 `CuHost` 中佔一個位置
- 新增第一項服務 `cubays.internals`（`cubays/service_internals.h`）：告知 mod 符號表是否已針對目前執行的 Cubase 組建驗證，以及未驗證的原因；檢查某個位址是否屬於 Cubase 的程式碼、某個 Cubase 虛擬函式表有多少個位置；並提供遇到無效指標也不會當機的記憶體複製
- 讓 mod 在停駐面板中繪製的文字欄位可以接收輸入，而不觸發 Cubase 快速鍵命令（`canvasTextInput`）：字母和空白鍵會進入文字欄位，文字欄位會像 Cubase 自己的文字欄位一樣攔下所有按鍵（輸入期間 Ctrl+S、F 功能鍵和 Alt+字母都不會作用）；離開文字欄位、點擊別處、Cubase 失去作用中狀態、彈出對話方塊或選單、面板被隱藏或 mod 重新載入時，所有快速鍵會立即恢復
- 當 mod 附帶介紹頁（`docs/index.html`）時，在 Settings > Mods 和 Mods 分頁中該 mod 的列上新增「Introduction」：在網頁瀏覽器中開啟已安裝 mod 資料夾裡的這個頁面，不需連網，內容也始終與已安裝的版本一致；沒有介紹頁的 mod 不會顯示
- 在 Settings > Mods 或 Mods 分頁中，「Install .zip」安裝 mod 之前先詢問：mod 是以你的權限在 Cubase 內執行的可執行程式碼，因此詢問中會列出 `mod.json` 中的 mod 名稱、版本和作者，並提醒只安裝來自你信任的來源的 mod；預設按鈕為「Cancel」，取消後不會安裝任何東西；由更新檢查所安裝的更新則不會詢問

### 修正
- 為其他 Cubase 組建所寫的符號表（`maps\<version>.json`）不再混入內建符號表的位址和偏移量：它沒有列出的項目只依特徵碼尋找，或保持關閉，不再讓 Cubays 在整個該組建上停用
- 修正在 Settings > Mods > Cubays 中，把處於開啟狀態的 Lower Zone Mods 分頁隱藏後再重新顯示，接著點擊該分頁會使 Cubase 當機的問題
- 修正使用中文介面時，Mods 分頁和 Settings > Mods 每次開啟都要約一秒才能建立頁面的問題：變更記錄的各行只在開啟其開關時才建立（頁面在你閱讀時被重建，也會保持捲動位置，展開著的 mod 保持展開，底部也不再被截掉一行），Cubays 還會記住 Cubase 量測過的中文文字寬度，因此第一次開啟約 0.13 秒，之後每次開啟都不到 0.02 秒

更早的版本請見英文版 [CHANGELOG](CHANGELOG.md)。
