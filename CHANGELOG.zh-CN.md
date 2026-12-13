[English](CHANGELOG.md) | 简体中文

# 更新日志

## 0.16.0 - 2026-12-13

### 改动
- 将 Settings > Mods 分类的模板扩展改为通过共享的皮肤扩展引擎挂载，不再使用单独的重定向钩子，使 Settings 模板能与 mod 及皮肤重载一起组合保持
- 为 Cubays 0.16.0 编译的 mod 需要 Cubays 0.16.0 或更新版本（旧版会拒绝并显示原因）；为 0.15.x 及更早版本编译的 mod 照常可用

### 新增
- 让 mod 扩展 Cubase 自带的皮肤模板（`skinTemplateExtend` / `skinTemplateRemove`）并注册命名视图工厂（`skinViewRegister` / `skinViewUnregister`），多个 mod 改动同一模板时可自动组合，皮肤重载后保留、mod 卸载后还原；同时新增写入皮肤控制器文本值（`valueSetText`）和刷新工程颜色设置页（`colorSetPageRefresh`）
- 在符号表中补充 Cubase 16.0.5 调色板、轨道着色与取色器相关符号，供 Layer 3 mod 使用
- mod 可以把自己的步骤放进项目的编辑历史：Ctrl+Z / Ctrl+Shift+Z、编辑 > 撤销 / 重做和编辑 > 历史记录像 Cubase 自己的步骤一样撤销和重做它们，一个分组把其中的 Cubase 命令和 mod 的步骤合成历史记录里的一行（SDK `undoPush`、`undoGroupBegin`、`undoGroupEnd`、`undoGroupAbort`、`undoInProgress`）；mod 没关上的分组会以 mod 的名字提交，不会让 Ctrl+Z 一直不可用

## 0.15.0 - 2026-12-13

### 新增
- 让 mod 为浮窗切换“总在顶端”：开启时始终保持在 Cubase 自己的窗口之上，但不盖住其他应用、也不在任务栏显示按钮；关闭时恢复为普通窗口，可退到工程窗口后面（SDK `floatWindowSetAlwaysOnTop`）

### 修复
- 修复浮窗里关闭插件模态对话框时，若同时开着隶属于工程窗口的“总在顶端”工具或插件窗口，工程窗口可能保持无响应的问题

## 0.14.3 - 2026-12-13

### 新增
- 启动时在 Cubays 日志里写一行，标明核心版本和这次构建的 git 短哈希（`Cubays core 0.14.3 (git abc1234)`），测试版本不用再比对 DLL 哈希就能分辨

## 0.14.2 - 2026-12-12

### 修复
- 拖动嵌入插件自带的右下角把它缩小时，不再留下一层层旧画面：插件让出的那块卡片区域会立刻重绘，不再等到插件下一次重绘之后

## 0.14.1 - 2026-12-12

### 修复
- 调制器面板移动时不再留下残影：拖动分隔线、滚动各行（滚动条或滚轮）或调整窗口大小时，不再出现重影的分隔线、面板残片或空白条；面板和它让出的区域会立刻重绘

## 0.14.0 - 2026-12-12

### 新增
- mod 可以在自己的画布里显示任意轨道的 Cubase 原生调制器面板，固定在那条轨道上，不随选择变化：工具栏、带 GUI 的卡片、添加调制器、卡片菜单、重命名、拖动排序、连接、学习和 Cubase 的调制器快捷键都和下方区域里一样可用，面板的“在窗口中打开”按钮打开 Cubase 的调制器窗口（SDK `trackModPanel`、`CU_EVENT_MOD_PANEL_CLOSED`）

## 0.13.0 - 2026-12-12

### 新增
- Cubays 自己的代码在 Cubase 主线程上出错时也显示带“重启”按钮的“需要重启”提示（以前只有 Mod 崩溃才显示），从提示启动起生效（更早的错误会保留，提示启动后显示；其他线程上的错误只写入日志）；反复出错只更新同一条提示和它的次数
- 出错之后，“重启”按钮会先在 Cubase 自己的提问框里询问是否保存当前项目的副本（保存副本、不保存、取消）：副本是项目旁边的新版本（文件 > 保存新版本；从未保存过的项目则用“另存为”，在该对话框里取消则 Cubase 继续运行，提示仍在），所以可能已损坏的状态不会覆盖项目文件；取消或按 Esc 则 Cubase 继续运行，提示仍在。只有会弹出这个询问时，提示下方的文字才提到可保存副本
- 出错之后，重启时把 Cubase 置于不稳定模式，这样重启过程中 Cubase 自己的保存询问会另存为新版本，而不是写回项目文件。若在那个询问里取消，该模式会保持：直到 Cubase 重启，保存都会另存为项目的新版本、自动保存关闭，提示里会写明；下次启动 Cubase 时会显示它的安全启动模式对话框。在 Cubays 无法设置该模式的 Cubase 版本上，提问里会说明 Cubase 之后可能还会询问是否保存项目本身

### 改动
- 把 Mod 崩溃时提示下方的文字从“请保存，然后重启 Cubase。”改为说明重启前可先保存项目副本

## 0.12.0 - 2026-12-12

### 新增
- 在“需要重启”提示里新增“重启”按钮：它运行 Cubase 自己的“重启应用程序”命令（文件菜单里的 Restart Application），所以项目有改动时由 Cubase 先询问是否保存，再由 Cubase 自己重新启动；按钮上显示 Cubase 为该命令使用的文字

## 0.11.0 - 2026-12-10

### 新增
- 让 mod 读取和设置轨道检查器“快速控制”标题栏上的按钮：全部读取、全部写入、从插件获取默认快速控制（只在该轨道有出厂快速控制时可用）、快速控制总开关（所有轨道共用一个设置），以及是否有槽位已分配（SDK `trackQcHeader`）

## 0.10.0 - 2026-12-05

### 新增
- 新增把轨道的调制器（LFO、包络跟随器等）开放给 mod，选中的轨道和任何被关注的轨道都可用：列出它们，并像插入效果一样使用每一个：名字、开关 / 旁通、参数、嵌入界面（SDK `modulatorCount`、`modulatorAt`、`insertKind`）
- 让 mod 像 Cubase 自己的调制器标签页一样添加、替换、删除轨道的调制器和调整顺序，也能全部旁通或全部删除（SDK `modulatorOpenSelector`、`modulatorRemove`、`modulatorMove`、`modulatorsBypassAll`、`modulatorsRemoveAll`）
- 让 mod 打开 Cubase 自己的调制器窗口，并钉在任意一条轨道上（SDK `modulatorsOpenWindow`）
- 让 mod 像调制器卡片上的“+”一样开启和关闭 Cubase 自己的调制学习，同时关掉轨道快速控制的学习，免得一次触碰两边都学到（SDK `modulatorLearn`）
- 让 mod 触碰一个插件参数而不改变它的值，让 Cubase 的学习能从 mod 自己的控件上学到（SDK `paramTouch`）
- 让 mod 列出、新建、修改（深度、极性、开关）、移动和删除轨道的调制连接，查询一个插件的哪些参数被调制、被谁调制，并读取被调制参数自己的值（SDK `modulationList`、`modulatorOutputs`、`modulationConnect`、`modulationSet`、`modulationRemove`、`modulationRetarget`、`paramRootValue`）
- 调制连接新建、删除或修改时通知用到这些功能的 mod（SDK `CU_EVENT_MODULATIONS_CHANGED`）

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
