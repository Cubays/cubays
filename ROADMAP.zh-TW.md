[English](ROADMAP.md) | [简体中文](ROADMAP.zh-CN.md) | 繁體中文 | [日本語](ROADMAP.ja.md)

# Cubays 更新路線圖

這裡記錄 Cubays 核心正在開發和計畫中的更新。內容僅為計畫而非承諾，先後順序與範圍可能調整。

已發布的內容請見[變更記錄](CHANGELOG.zh-TW.md)。

## 下一步

- **1.3.0：已發布預先發行版本** [1.3.0-pre.11](https://github.com/Cubays/cubays/releases/tag/v1.3.0-pre.11)，與 [Cunductor 0.7.0](https://github.com/Cubays/cubays-cunductor) 一起：AI 用戶端可以透過 MCP（Model Context Protocol）讀取和修改開啟中的專案。穩定版仍是 1.2.1。
- **1.3.0 正式版**：處理預先發行版本收到的回報，補上 Cunductor 還缺的部分。Cunductor 同時成為 1.0.0。
- **1.4.0（評估中）：Cunity，或其他方向**：Cunity：多人即時共同編輯同一個 Cubase 專案。最終做哪一個，依使用者的需求決定。
- 調查並修正切換或開啟專案時的介面停頓問題。

## 已計畫

- **在 Settings > Mods 管理 mod**：關閉掛鉤 Cubase 的 mod 時立即生效（只有更新這類 mod 仍需重新啟動），提示文字會說明將發生什麼事、何時生效。
- **完整多語系在地化**：將 Cubays 核心、**Settings > Mods** 和核心文件翻譯成 Cubase 16 支援的所有語言（英文、德文、法文、西班牙文、義大利文、葡萄牙文、日文，以及簡體中文和繁體中文），並依 Cubase 的語言設定切換。
- **介面潤飾**：Cubays 彈出選單的鍵盤操作、旋鈕弧線的端點樣式，以及淺色模式下的顏色備用值。
- **安裝程式的中文支援**：為 Windows 安裝程式的精靈視需要加入簡體中文支援。
- **mod 作者的檢查腳本**：檢查 mod 是否只在 `src/cubase/` 中呼叫 Cubase 內部功能，以及接觸點表的每個項目是否都有錨點和已驗證的組建。
- **核心掛鉤併入同一條鏈**：核心加在 Cubase 函式上的每個掛鉤，都併入與 mod 掛鉤相同的鏈；兩個掛鉤真正衝突時，記錄檔會寫明雙方。
- **共用的接觸點清單**：在 mod 指南中列出各 mod 接觸的 Cubase 函式，來源是官方 mod 以及公開 `cubase.json` 的社群 mod 的接觸點表，並與核心掛鉤的函式並列。若已有其他 mod 接觸同一個函式，請提議核心服務，不要再寫一份。服務提案表單可選擇附上接觸點報告，報告在作者自己的電腦上產生（不會自動傳送任何資料）。

## 徵求的服務

由 mod 作者提議、我們已採納的核心服務，每項一行：內容、目標版本和 issue 連結。目前尚無。

需要某項沒有任何服務提供的 Cubase 功能嗎？何時先發想法、何時提交 [Service proposal 表單](https://github.com/Cubays/cubays/issues/new?template=service-proposal.yml)，請見 [CONTRIBUTING.zh-TW.md](CONTRIBUTING.zh-TW.md#當你的-mod-需要存取-cubase-內部功能)；提案的運作方式請見 [MODS.md](docs/MODS.md#proposing-a-core-service)（英文）。所有提案及其狀態，就是帶有 [`service-proposal`](https://github.com/Cubays/cubays/issues?q=label%3Aservice-proposal) 標籤的 issue。

## 日後／構想

- **右側區域的 Mods 分頁**：在右側區域為 Cubays 自己的 Mods 分頁提供位置，並配合窄區域設計版面。
- **核心熱重載**：拆分核心，讓核心更新時不必重新啟動 Cubase 即可重新載入。
- **mod 標籤與當機後自動停用**：在 **Settings > Mods** 加入簡單的標籤或分類來整理 mod，並可選擇在 mod 當機後自動停用它。
- **mod 內部功能宣告**：mod 在 `mod.json` 中以 `"internals"` 宣告所使用的 Cubase 內部功能；核心在 mod 的程式碼執行前解析這些項目，若有缺漏，就讓該 mod 維持未啟用，並在 **Settings > Mods** 顯示一則提示。
- **Settings > Mods 中的接觸點**：列出 mod 的 Cubase 接觸點，以及其中哪些在目前的 Cubase 組建上失敗。
- **mod 清單**：收錄 Cubays mod（官方和社群）的清單；日後 **Settings > Mods** 可以讀取它。
- **相似音色**：為樂器軌列出聽起來相近的預設，點一下就能在歌曲裡試聽。
- **重新取樣到取樣器軌道**：一步把選取的小節變成新的取樣器軌道。
