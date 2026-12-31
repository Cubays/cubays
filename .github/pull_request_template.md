<!--
A pull request is for a real change: a core change or an SDK example. A new service needs an accepted proposal first.
How we take a pull request in (merged as it is, or with small changes by us; larger changes are yours to make):
https://github.com/Cubays/cubays/blob/main/CONTRIBUTING.md#pull-requests
This template is a guide: extra sections are welcome, but please keep the headings so others can find their way.

PR 只用于真正的改动：核心改动或 SDK 示例。新服务要先有被采纳的提案。
PR 如何被采纳（原样合并，或由我们小改后并入；要大改的由你来改）见上面的链接。
本模板仅供参考：欢迎增加内容，但请保留各级标题，方便别人阅读。
-->

## Kind
- [ ] Core change (a fix or an improvement, or the code of an accepted proposal)
- [ ] SDK example

Put an SDK example in a folder of its own with a short README; we choose its final place when we take it in.

## What changed and why

## Build and self-tests
`scripts\build.ps1` builds the core and runs the self-tests. Does it pass? If a self-test fails, which one, and does it also fail without your change? For an SDK example, also say how you built it.

## Tried in Cubase
What you tried in a real Cubase with the version you send, what you expected and what came back, and the exact build (for example `16.0.10.208`). Add proof: log lines, screenshots or a recording. Say what still fails or is not tested.

## Something to look at
If the effect can be seen: a recording, screenshots, or a link to an HTML page. Say which parts of it show the real Cubase.

## Accepted proposal
The issue link, if there is one.

## Licence
- [ ] I may submit this, and I license what I post here under the licences this repository uses: GNU GPL version 3 with the additional permissions in LICENSE-EXCEPTION for the core, MIT for the SDK (sdk/, so the adapter header).
