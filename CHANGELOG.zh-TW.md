[English](CHANGELOG.md) | [简体中文](CHANGELOG.zh-CN.md) | 繁體中文 | [日本語](CHANGELOG.ja.md)

# 變更記錄

## 1.3.0 - 2026-12-31

### 變更
- 使用 Ninja 或 NMake 建置 RelWithDebInfo 版本時啟用編譯器最佳化
- 安裝 Cubays 後，Cubase 啟動快約十秒，有沒有開啟 mod 都一樣
- 開啟 Cuantify 和 Currentern 時，Cubase 啟動快幾秒；在執行中的 Cubase 裡開啟它們，也不再卡住幾秒
- Cubays 的頁面、通知、對話框和提示只寫名稱、狀態和錯誤，不再寫解釋性的句子

### 新增
- Mod 可以在 Cubays 分頁列的名稱旁顯示狀態燈。
- 為 mod 作者擴充實驗性的核心服務 `cubays.exp.plugins`：mod 可以找到軌道上的樂器，讀取樂器或插入效果的名稱與參數（數值、文字、是否被調變、自動化讀取與寫入），並修改樂器的參數；`statePrint` 用一個數字代表外掛的整個狀態，並給出預設名稱（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.arrange`：mod 可以在小節、拍與秒之間換算，讀取 MIDI 分段和音符，並建立或編輯軌道、MIDI 分段和音符，在 Cubase 的編輯歷史中只占一行；還可以讀取、寫入和刪除 MIDI 分段裡的控制器（CC、彎音、觸後、音色切換），支援漸變和曲線，複製、移動、重新命名和靜音分段，調整軌道順序和顏色，管理軌道版本（Track Versions），列出每條軌道所在的資料夾和 Cubase 顯示的編號（包括隱藏的和收合的資料夾裡的），新增資料夾軌和其他各種軌道並把軌道移進資料夾，還能列出編輯歷史裡的各列，一次退回到自己某一列之前（前提是比它新的列也都是它自己的）；`partContent` 和 `trackContent` 可查出分段或它自己建立的軌道裡是否還有其他讀取方式看不到的內容，以及一個分段的內容由幾處共用；Cubase 中有文字欄位開啟時，`trackDelete` 和 `rowUndo` 回傳 BUSY（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.mixer`：mod 可以讀取和設定混音通道的音量、聲像、靜音與獨奏，並在寫入前得知自動化或獨奏是否會讓該值失效、哪些連結的通道會一起變動；`CuMixChannelInfo.leadsValues` 說明通道的哪些值即使只想改它自己也會帶動其他通道（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.image`（`cubays/service_image.h`）：mod 可以載入圖片檔（PNG、動態 PNG、GIF、WebP、JPEG），以靜止或循環動畫的形式畫到自己的畫布上，支援柔和的半透明邊緣和任意大小（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.chain`：mod 可以尋找已安裝的外掛，載入、替換和移除插入效果器與樂器，連同狀態一起放回原本的外掛，讀取和設定混音通道的發送與輸出，把插入效果器移到別的插槽，讀取和設定軌道的 MIDI 輸出與通道（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.modulation`（`cubays/service_modulation.h`）：mod 可以把調變器連接到外掛參數、音量、聲像或發送，並設定深度和極性；`cubays.exp.chain` 可以新增、移除和略過調變器，`cubays.exp.plugins` 可以修改它們的數值（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.quick_controls`（`cubays/service_quick_controls.h`）：mod 可以讀取任意音軌和外掛的 Quick Controls 指向什麼、改變指向，並得知使用者在外掛視窗裡動了哪個控制項（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.automation`（`cubays/service_automation.h`）：mod 可以讀取和寫入音量、聲像、靜音、發送以及插入效果器和樂器參數的自動化曲線，並切換 Read 與 Write；曲線在 `cubays.exp.arrange` 的一次編輯裡寫入，所以曲線和它的軌道、音符可以在 Cubase 的編輯歷史中只占一行（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.song`（`cubays/service_song.h`）：mod 可以播放、停止和定位，設定定位點與循環播放，修改樂曲開頭的速度和拍號，把 WAV 或 AIFF 檔放到一條新的音訊軌道上，並把總混音或選定軌道的某一段算成 WAV 檔（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.audio`（`cubays/service_audio.h`）：mod 可以讀取專案裡的音訊事件，並剪切、移動、複製、修剪、刪除、找回、淡入淡出、交叉淡化、移調、拉伸、靜音和命名它們，可與軌道、音符、自動化合為 Cubase 編輯歷史中的一行（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.global`（`cubays/service_global.h`）：mod 可以讀取和寫入樂曲任意位置的速度變化、速度漸變和拍號，和弦軌道的和弦與編排軌道的段落，並新增、修改和刪除標記（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.time`（`cubays/service_time.h`）：mod 可以在樂曲裡插入空小節、刪除小節、把小節複製到另一處，作用於全部或部分軌道，連同自動化、速度、拍號、標記、和弦和段落；`cubays.exp.arrange` 和 `cubays.exp.audio` 可以分割、黏合和重複 MIDI 分段和音訊事件（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.expression`（`cubays/service_expression.h`）：mod 可以讀寫歌曲中音符和分段的音符表達、表達映射和發音法（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.pattern`（`cubays/service_pattern.h`）：mod 可以看到軌道上的 Pattern 事件，並讀取它們播放的 Pattern 及其中的軌道和步（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.modifiers`（`cubays/service_modifiers.h`）：mod 可以讀取和設定軌道以及樂器堆疊各層的 MIDI 修改器；`cubays.exp.arrange` 的 `partCopyShared` 可以把 MIDI 分段的共享副本放到另一條軌道上（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.view`（`cubays/service_view.h`）：mod 可以查看目前選取了什麼，替使用者選取軌道、MIDI 分段和音符並把原本的選取放回去，還可以把某條軌道、某段時間或編輯器裡的某個分段顯示出來（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.history`（`cubays/service_history.h`）：mod 可以讀取 MixConsole 歷史和編輯歷史裡改了什麼；`cubays.exp.mixer_history` 的 `keepApart` 讓 mod 的變更和使用者對同一數值的下一次操作各占一列（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.project`（`cubays/service_project.h`）：mod 可以詢問目前使用中的是哪個專案檔，並在編輯前確認預覽是否仍屬於它；`key` 是每個開啟中的專案（包括從未儲存過的）的編號，在專案關閉前維持不變，Cubase 執行期間也不會再分給別的專案；`name` 是視窗標題中顯示的專案名稱，僅供顯示（感謝 CartersofBarbel）（內部變更，對使用者沒有變化）
- 核心服務 `cubays.internals` 新增 `enableHooks`（給 mod 作者）：mod 啟動時裝的鉤子現在一起生效，呼叫它可讓這些鉤子立即生效（內部變更，使用者不會察覺）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.backdrop`（`cubays/service_backdrop.h`）：mod 可以在專案視窗的事件後面和 Key Editor 的音符後面放一張圖片，內容捲動、縮放或播放時它停在原處（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.marks`（`cubays/service_marks.h`）：mod 可以在專案視窗裡為事件和軌道加上細邊框，不更動它們的顏色（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.meters`（`cubays/service_meters.h`）：mod 可以讀取混音台通道的電平表，並得知各通道在歌曲的哪裡超過 0 dB、超了多少、幾次（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.popup`（`cubays/service_popup.h`）：mod 可以在 Cubase 的某個檢視上開啟一個從不搶鍵盤焦點的小面板，並指定它開啟期間接收哪幾個鍵（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.commands`（`cubays/service_commands.h`）：mod 可以列出 Cubase 自己的指令、使用者的巨集及其快速鍵，查詢 Cubase 目前是否接受某個指令、指令會交給哪個視窗，並像按下快速鍵一樣執行它（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.sampler`（`cubays/service_sampler.h`）：mod 可以新增取樣器軌道、把聲音載入其中，並讀取和設定它的控制項（內部變更，對使用者沒有變化）
- 為 mod 作者擴充實驗性的核心服務 `cubays.exp.arrange`：mod 可以為軌道版本改名、用 `trackCreate` 新增取樣器軌道，並把 Cubase 的編輯歷史復原到自己的某一列為止，壓在上面的別人的列一併復原（內部變更，對使用者沒有變化）
- 為 mod 作者擴充實驗性的核心服務 `cubays.exp.audio`：mod 可以像 Sample Editor > Definition 那樣修改事件所用的音訊片段（Follow Tempo、速度、拍號、小節長度），讀寫事件內部的音量曲線和淡入淡出的形狀，對事件執行 Cubase 的 Direct Offline Processing（直接離線處理），也可以把跟隨速度的音訊分段和片段移到速度不同的地方（內部變更，對使用者沒有變化）
- 為 mod 作者擴充實驗性的核心服務 `cubays.exp.song`：匯入時可以指定聲音保持原長度還是跟隨速度，算繪使用專案的取樣率和 24 bit（內部變更，對使用者沒有變化）
- 為 mod 作者新增實驗性的核心服務 `cubays.exp.mixdown`（`cubays/service_mixdown.h`）：mod 可以讓 Cubase 一次匯出多個通道的某一段，每個通道一個 WAV 檔，可帶尾音，並可選用匯出音訊混音裡的各種效果模式（內部變更，對使用者沒有變化）
- 為 mod 作者新增：mod 的設定裡可以有按鈕，也可以有執行時才由 mod 提供選項的單選項（`mod.json` 中的 `button` 和 `liveOptions`，實驗性的核心服務 `cubays.exp.settings`）（內部變更，對使用者沒有變化）
- 在記錄檔和「設定 > Mods」中顯示 Cubays 預先發行版的完整版本號（例如 1.3.0-pre.1）
- 為 mod 作者新增 `CU_FLOATWIN_TASKBAR`：mod 的視窗可以在工作列中有自己的按鈕，開啟、關閉或切換專案時視窗保持開啟

### 修正
- 修正在 Back up Project、Save As、Save New Version 之後，同時開啟兩個專案時，或在已刪除的專案旁儲存新專案時，mod 為專案保存的資料（例如 Terminal 的歷史記錄）遺失或跑到別的專案上的問題
- 修正其他程式讓處理器持續忙碌時，裝有 Cubays 的 Cubase 啟動或關閉可能多花長達幾分鐘的問題
- 設定、快速鍵命令或專案資料因檔案正被短暫占用而無法儲存時，現在會自動重試，不再直接遺失這次變更
- 修正 mod 的視窗重新開啟時回到上上次的位置、要重新啟動 Cubase 才恢復正常的問題
- 修正 Cubase 切換到另一個專案時，mod 的視窗還停在畫面上的問題
- 修正 mod 把展開的自動化分軌或 take 分軌當成獨立軌道的問題：軌道清單（SDK `trackList`）不再包含這些分軌，選取分軌時，作用中的軌道是它所屬的那條軌道
- 修正先前的 Cubase 關閉時卡住、尚未完全結束時，新開啟的 Cubase 當機或停止回應不會被 Cubays 記錄的問題
- 修正 Cubase 停止時，mod 在 HALion 7、HALion Sonic 和 Groove Agent SE 裡改的參數又變回舊值的問題
- 修正 mod 第一次用到 Cubays 的某個部分（例如讀取軌道、分段或音訊事件）時，Cubase 會卡住幾秒的問題
- 修正推子剛移動過、緊接著移除它的軌道後，MixConsole History 不再記錄的問題
- 修正 mod（例如 Cunductor）用過某個分段或音訊事件之後，Cubase 將它從歷史記錄中丟棄時可能當機的問題
- 修正 mod（例如 Cunductor）剛改過某條軌道的 Channel Strip、插入效果或樂器就移除它時（例如撤回一輪），Cubase 可能當機的問題
- 修正 mod（例如 Cunductor）新增的編組軌道和 FX 通道軌道沒有音訊聲道的問題：傳送到這種 FX 通道沒有聲音，把軌道輸出到這種編組後，匯出音訊混音會讓 Cubase 停止回應
- 防止 Cunductor 等 Mod 為曾經有過調變器的推桿再次加入調變器時，推桿回到更早的設定
- 當發送電平由調變器控制時，保持 Cunductor 等 Mod 寫入的電平
- 防止由調變器控制的推桿或其他數值自行跳到另一個被調變數值的設定上（例如貝斯從 -3 dB 跳到編組的 +1 dB）：這是 Cubase 本身在有兩個或更多被調變數值時的問題
- Cunductor 等 Mod 為正被調變器推動的數值寫曲線時，曲線範圍之外保持該數值原來的設定，而不是調變器當時把它推到的位置
- 修正 Cunductor 等 Mod 在以小節為時基的軌道和以秒為時基（線性時基）的軌道之間複製 MIDI 分段後，專案儲存並重新開啟時音符彼此拉得很遠的問題：現在會拒絕這樣的複製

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
