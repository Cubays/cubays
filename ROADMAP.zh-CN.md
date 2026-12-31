[English](ROADMAP.md) | 简体中文 | [繁體中文](ROADMAP.zh-TW.md) | [日本語](ROADMAP.ja.md)

# Cubays 更新路线图

这里记录 Cubays 核心正在开发和计划中的更新。内容仅为计划而非承诺，先后顺序与范围可能会调整。

已发布的内容见 [更新日志](CHANGELOG.zh-CN.md)。

## 下一步

- **1.3.0：已发布预发布版本** [1.3.0-pre.11](https://github.com/Cubays/cubays/releases/tag/v1.3.0-pre.11)，与 [Cunductor 0.7.0](https://github.com/Cubays/cubays-cunductor) 一起：AI 客户端可以通过 MCP（Model Context Protocol）读取和修改打开的工程。稳定版仍是 1.2.1。
- **1.3.0 正式版**：处理预发布版本收到的反馈，补上 Cunductor 还缺的部分。Cunductor 同时成为 1.0.0。
- **1.4.0（考虑中）：Cunity，或其它方向**：Cunity：多人实时编辑同一个 Cubase 工程。最终做哪一个，看用户需求决定。
- 排查并修复切换或打开工程时的界面卡顿问题。

## 已计划

- **在 Settings > Mods 管理 mod**：关闭挂钩 Cubase 的 mod 时立即生效（只有更新这类 mod 仍需重启），提示文字写明会发生什么、何时生效。
- **完整多语言本地化**：将 Cubays 核心、**Settings > Mods** 及核心文档翻译为 Cubase 16 支持的全部语言（英语、德语、法语、西班牙语、意大利语、葡萄牙语、日语，以及简体中文和繁体中文），跟随 Cubase 自身语言设置切换。
- **界面打磨**：Cubays 弹出菜单的键盘导航、旋钮弧线端帽以及浅色模式下的颜色回退。
- **安装器中文支持**：为 Windows 安装程序的向导按需补充简体中文支持。
- **Mod 作者检查脚本**：检查 mod 是否只在 `src/cubase/` 中调用 Cubase 内部接口，以及接触点表的每个条目是否都有锚点和已验证的版本。
- **核心 hook 并入链**：核心加在 Cubase 函数上的每个 hook 都并入与 mod 的 hook 相同的链；两个 hook 真正冲突时，日志会写明双方。
- **共享接触点清单**：在 mod 指南中列出各 mod 用到的 Cubase 函数，来源是官方 mod 和公开了 `cubase.json` 的社区 mod 的接触点表，与核心挂钩的函数列在一起。若已有其他 mod 用到同一个函数，请提议核心服务，不要再写一份。服务提议表单可选附上接触点报告，在作者自己的电脑上生成（不会自动发送任何数据）。

## 征集的服务

mod 作者提议、我们已接受的核心服务，每项一行：内容、目标版本和 issue 链接。目前还没有。

需要某个现有服务没有提供的 Cubase 功能？什么时候先发想法、什么时候提交 [Service proposal 表单](https://github.com/Cubays/cubays/issues/new?template=service-proposal.yml)，见 [CONTRIBUTING.zh-CN.md](CONTRIBUTING.zh-CN.md#给需要直接访问-cubase-内部的作者)；提案流程见 [MODS.md](docs/MODS.md#proposing-a-core-service)（英文）。所有提案及其状态都是带 [`service-proposal`](https://github.com/Cubays/cubays/issues?q=label%3Aservice-proposal) 标签的 issue。

## 远期 / 构想

- **右侧区域的 Mods 标签**：为 Cubays 自己的 Mods 标签提供右侧区域的位置，并配一套适合窄区域的布局。
- **核心热重载**：拆分核心结构，使核心更新无需重启 Cubase 即可重新加载。
- **Mod 标签分类与崩溃自动禁用**：在 **Settings > Mods** 中提供简洁的标签或分类来整理 mod，并支持在 mod 崩溃后自动禁用。
- **Mod 内部接口清单**：mod 在 `mod.json` 中用 `"internals"` 声明所使用的 Cubase 内部接口；核心在 mod 代码运行前解析这些条目，若有缺失则保持该 mod 未激活，并在 **Settings > Mods** 显示一条提示。
- **Settings > Mods 中的接触点列表**：列出 mod 使用的 Cubase 接触点，以及其中哪些在当前 Cubase 版本上失败。
- **Mod 列表**：收录 Cubays mod（官方和社区）的列表；之后 **Settings > Mods** 可以读取它。
- **相似音色**：为乐器轨列出听起来相近的预设，点一下就能在歌曲里试听。
- **重采样到采样器轨道**：一步把选中的小节变成新的采样器轨道。
