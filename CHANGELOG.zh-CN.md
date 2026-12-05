[English](CHANGELOG.md) | 简体中文

# 更新日志

## 0.9.0 - 2026-12-05

### 新增
- 新增按项目保存的 mod 数据：mod 可以为当前项目读取、写入和删除自己的键（JSON 文本），可存在本机，也可存在项目文件夹的 `Cubays` 文件夹里随项目一起带走（SDK `projectDataGet`、`projectDataSet`、`projectDataDelete`）
- 项目文件改名、项目文件夹移动后，数据保持不变；另存为、另存为新版本、备份项目和复制文件夹各得一份自己的数据副本，之后互不影响
- Settings > Mods 中，为存有数据的 mod 提供“清除这个项目的”和“清除所有项目的”按钮，每个都先用 Cubase 自己的确认框询问
- 数据被清除时通知该 mod（SDK `CU_EVENT_PROJECT_DATA_CLEARED`）
- 打开的项目变成另一个文件时（第一次保存，此后才能写入；另存为；另存为新版本），通知用到按项目数据的 mod（SDK `CU_EVENT_PROJECT_FILE_CHANGED`）
- 下方区域 > Cubays > Mods 中，有设置项的 mod 那一行多了一个齿轮按钮：点它打开 Settings 并显示这个 mod 的设置；Settings 已经打开时，直接切到那里

## 0.8.0 - 2026-12-04

### 新增
- 新增把轨道自己的 8 个快速控制（检查器里的那组）开放给 mod，选中的轨道和任何被关注的轨道都可用：读取每个槽位的参数、它属于谁和当前值，把插入效果的参数分配上去，清除一个槽位或全部（SDK `trackQcRead`、`trackQcAssign`、`trackQcClear`）
- 让 mod 像转动检查器里的旋钮一样调节轨道快速控制，并写入自动化（SDK `trackQcEdit`）
- 让 mod 在轨道上开启和关闭 Cubase 自己的快速控制学习，嵌入的插件界面里触碰的参数也能学到（SDK `trackQcLearn`）
- 轨道的快速控制被分配或清除、学习开启或关闭时，通知用到这些功能的 mod（SDK `CU_EVENT_TRACK_QC_CHANGED`）

## 0.7.0 - 2026-12-04

### 新增
- 新增让 mod 按工程顺序列出工程窗口显示的所有轨道，并读取每条轨道的名称、颜色、类型，以及是否启用、是否选中、是否有插入效果（SDK `trackList`、`trackInfo`）
- 新增让 mod 关注任意轨道，而不只是选中的那条：它的插入效果可以读取、开关、旁通和嵌入，轨道被隐藏或位于折叠的文件夹里时照样可用（SDK `trackWatch`）
- 轨道被重命名、改颜色、禁用、启用、删除或恢复，或轨道列表变化时，通知用到这些功能的 mod（SDK `CU_EVENT_TRACKS_CHANGED`）

### 改动
- 轨道在禁用 / 启用轨道、撤销删除之后保持同一个句柄；重命名后立即读到新名称

## 0.6.0 - 2026-12-04

### 改动
- Settings > Mods 的“位置”选项列出 mod 支持的所有区域（下方区域、右侧区域、左侧区域、通道列）
- 为 Cubays 0.6.0 编译的 mod 需要 Cubays 0.6.0 或更新版本（旧版会拒绝并显示原因）；为 0.5.x 编译的 mod 照常可用

### 新增
- 新增 mod 的轨道检查器段落：mod 可以在检查器里加一个自己的可折叠段落，使用 Cubase 自己的标题栏，列在“设置段落”里，只在它选定的轨道类型上显示，高度可由它更改；Cubase 会在重启后保留它的顺序和展开状态（SDK `inspectorSectionRegister`、`inspectorSectionUnregister`、`inspectorSectionSetHeight`、`canvasInspectorTrack`）
- 新增左侧区域作为 mod 标签的位置：有 mod 把标签放在那里时，“观测区 / 可见通道”旁边或观测区左边较窄的“通道”列里会出现一个 Cubays 标签，没有时就消失（SDK `CU_ZONE_LEFT`、`CU_ZONE_CHANNEL`）

## 0.5.1 - 2026-12-04

### 修复
- 修复显示缩放为 125% / 175% 时，每次在下区域或右侧区域打开 Cubays 标签，Cubase 主窗口都会变矮一点、并退出最大化的问题
- 修复某个 mod 在后台线程读取设置、同时另一个 mod 正在重新加载时可能崩溃的问题
- 修复 Cubase 较晚才排好重新打开的区域，或稍晚才找到标签在区域中的位置时，Cubays 标签可能一直尺寸不对的问题
- 修复 mod 在线程栈快用尽处崩溃时，可能让该线程失去栈溢出保护的问题

## 0.5.0 - 2026-12-03

### 新增
- 在 mod API 里新增插件自己的 8 个快速控制，与 Cubase 的 QC 条、Focus QC 和 MIDI Remote 用的是同一组
- 新增给 mod 用的快速控制学习，嵌入的插件界面里也能用
- 新增让 mod 在画布里显示 Cubase 的调制连接视图
- 新增让 mod 在编辑器窗口里打开画布，行为和 MixConsole、Key Editor 一样（有自己的任务栏按钮，记住大小和位置，Cubase 的按键命令可用）
- 新增让 mod 在这种窗口里嵌入插件界面，Cubase 的菜单、快速控制条和调制连接抽屉都能用
- 避免为其他 Cubays 版本编译的 mod 让 Cubase 崩溃：旧 mod 只获得它认识的函数，新 mod 会被拒绝并显示原因
- 编辑器窗口里的插件对话框打开时，Project 窗口保持禁用，和下方区域一致
- 嵌入的插件界面被关闭、隐藏或其 mod 重新加载时，插件已打开的对话框、消息框或菜单照常可用
- 在 mod API 里新增 `canvasInActiveProject`：告诉 mod 某个画布是否在活动工程的窗口里

## 0.4.1 - 2026-12-04

### 修复
- 修复显示缩放为 125% / 175% 时，每次在下区域或右侧区域打开 Cubays 标签，Cubase 主窗口都会变矮一点、并退出最大化的问题
- 修复某个 mod 在后台线程读取设置、同时另一个 mod 正在重新加载时可能崩溃的问题
- 修复 Cubase 较晚才排好重新打开的区域，或稍晚才找到标签在区域中的位置时，Cubays 标签可能一直尺寸不对的问题
- 修复 mod 在线程栈快用尽处崩溃时，可能让该线程失去栈溢出保护的问题

## 0.4.0 - 2026-12-03

### 新增
- 新增 mod 文本设置类型：mod 在 `mod.json` 里声明 `"type": "text"`，Settings > Mods 就为它显示一个 Cubase 文本框；清空文本框或值有误时，退回声明的默认值

## 0.3.1 - 2026-12-03

### 修复
- 修复关闭再打开区域后 Cubays 标签尺寸不对的问题（下方区域里太窄，右侧区域里看不见），以前要切换一次标签才恢复：现在一打开就占满整个区域

## 0.3.0 - 2026-12-03

### 新增
- 新增 mod 标签对右侧区域（Right Zone）的支持：有 mod 把标签放在 Project 窗口的右侧区域时，那里出现一个 Cubays 标签，没有时就消失
- 在 Settings > Mods 里为同时支持两个区域的 mod 新增“位置”选项（下方区域 / 右侧区域）：标签立即移过去，选择在重启后保留
- 新增 mod SDK 函数：在指定区域放标签（`zoneTabRegisterIn`、`zoneTabUnregisterIn`、`canvasZone`），切换标签和区域时保持不变的原生子窗口（`childView*`），由 Cubase 拥有的浮动窗口（`floatWindow*`），以及当前工程所在的文件夹（`projectDir`）；崩溃隔离同样覆盖它们的回调

## 0.2.0 - 2026-11-28

### 新增
- 新增 mod 崩溃隔离：mod 代码里的崩溃只会停掉这个 mod，在 Settings > Mods 里显示为已崩溃，重新加载后才恢复
- 当崩溃的 mod 挂钩或修补了 Cubase，或故障出在 Cubase 自身的代码里时，让 Cubase 进入它自己的不稳定模式：第一次会弹出 Cubase 原生的错误对话框，Cubays 弹出点名该 mod 的提示，之后每次保存都会另存为新版本文件，原工程保持不变
- Cubays 自身出错并跳过出错的那一步继续运行时，在 Settings > Mods 里显示提示
