# Cubays

[English](README.md) | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | 日本語

> 英語版 6164852 からの翻訳です。内容に相違がある場合は英語版が優先されます。

Steinberg Cubase 16 用の Mod ローダーです。Cubase のプロセス内で動く小さなコンポーネントが 1 つあり、Mod はフォルダーまたは `.zip` ファイルを置くだけで、Cubase が起動時に読み込みます。Mod は Lower Zone、Right Zone、Left Zone へのタブ、Inspector へのセクション、キーコマンド、設定ページなどを追加でき、すべて Cubase 自体の色とアイコンで描画されます。

**Cubays 1.2.1**、Mod API バージョン 4。動作する Cubase は 1 つのビルド、Cubase Pro 16.0.10.208 だけです。それ以外のビルドでは Cubays は無効のままとなり、対応しているビルドと実行中のビルドを示す小さなポップアップを表示します。16.0.10.208 では次を確認済みです: シンボルの解決、設定 > Mods、編集履歴、プロジェクトの保存、Quick Controls、および Insert Rack、Terminal、VST History、Custom の各 Mod。Cubays 1.2.0 全体は Cubase Pro 16.0.10.208 で手動テストしました。

> Steinberg とは無関係です。正規ライセンスの Cubase が必要です。Cubays が Cubase のライセンス管理に手を加えることは一切ありません。Cubase のライセンス管理をクラック、回避、改ざんするフォークや Mod は、ここでは受け付けません。
> Cubase および Steinberg は Steinberg Media Technologies GmbH の商標です。

- **Cubase のファイルは変更しません。** Cubays は、Steinberg の *Shared Components* フォルダーにコンポーネントを 1 つ（`Cubays.dll`）追加します。Cubase はこのフォルダーから「Service」コンポーネントを読み込みます（Komplete Kontrol や WaveLab Exchange も同じ方法で読み込まれます）。これを削除すれば、Cubase は標準の状態に戻ります。
- **ホットリロード。** Mod はシャドウコピーから実行されるため、Mod のファイルを置き換えると、タブも含めて約 1 秒でリロードされます。Settings > Mods での Mod のオン／オフは、すぐに反映されます。
- **ネイティブな外観。** Mod は Cubase 自体の色、フォント、*Steinberg Icons* フォントで描画します。これらは実行時にインストール済みの Cubase から読み込まれます。Cubase のものは何も Cubays に同梱されていません。
- **バージョンへの耐性。** Cubase の内部関数は、組み込みのシンボルテーブル（RVA + バイトパターン）から名前で解決されます。`%APPDATA%\Cubays\maps\` にマップファイルを置くと、別の Cubase ビルド向けにエントリーを追加または上書きできます。

## インストール

1. [Releases](https://github.com/Cubays/cubays/releases) ページから `Cubays-Setup-1.2.1.exe` をダウンロードします。
2. Cubase を閉じてから実行します。コンポーネントを `C:\Program Files\Common Files\Steinberg\Shared Components` に入れるため、管理者権限が必要です。ウィザードはライセンスを表示し、Cubase 16 のフォルダーを探して（バージョンも確認して）インストールします。ほかに選択肢はありません。
3. Cubase を起動します。**Settings > Mods**（Key Commands の下）が Cubays の拠点です。Mod のインストール、切り替え、リロードはここで行います。ログは `%APPDATA%\Cubays\cubays.log` です。

更新するには、Cubase を閉じた状態で、新しいセットアップを古いものの上から実行します。

### アンインストール

**Settings > Apps > Installed apps > Cubays > Uninstall**（Windows の「設定 > アプリ > インストールされているアプリ」）を使うか、`C:\Program Files\Cubays` にあるアンインストーラーを実行します。Cubase は閉じておく必要があります。アンインストーラーは常に `Cubays.dll` コンポーネントとコア（`%APPDATA%\Cubays\runtime`）を削除し、その後で**データを残すか削除するか**を尋ねます（設定、インストールした Mod、ログ、プロジェクトごとの記録、Terminal のブラウザーデータ）。サイレント：`unins000.exe /VERYSILENT` はデータを残し、`/REMOVEDATA` を加えるとデータも削除します。

1 つだけ、自動では見つけられないものがあります。Cubays は、プロジェクトごとのデータを持つ Mod を使うプロジェクトのフォルダー内に、小さな `Cubays` フォルダーを作ります。これらを消去するには、アンインストールの前に Cubase で **Settings > Mods > Clear for All Projects** を使ってください。そうしなかった場合は、不要になったときに、プロジェクト内の `Cubays` フォルダーを手で削除してください。

## Cubays のファイルの保存場所

| 内容 | 場所 |
|---|---|
| Cubase が読み込むコンポーネント | `%CommonProgramFiles%\Steinberg\Shared Components\Cubays.dll`（`HKLM\SOFTWARE\Steinberg\Shared Components\Path` で示されるフォルダー。読み取りのみ） |
| コア、Settings ページ、ライセンス | `%APPDATA%\Cubays\runtime\`（`CubaysCore.dll`、`ui\ui.dll`、`licenses\`） |
| Mod | `%APPDATA%\Cubays\mods\<id>\` |
| 設定 | `%APPDATA%\Cubays\` 内の `mods.json`（どの Mod がオンか、どのゾーンか）、`tabs.json`（タブの順序）、`settings\<mod>.json`、`window-rects.json`、`keycommands.json`（Cubays のコマンドのキー割り当てのバックアップ） |
| ログ | `%APPDATA%\Cubays\cubays.log`（+ `cubays.prev.log`。コンポーネントの起動に失敗した場合は `stub.log`） |
| このコンピューターでのプロジェクトごとの記録 | `%APPDATA%\Cubays\projects\<project id>\` |
| ホットリロード用のコピー | `%LOCALAPPDATA%\Cubays\shadow\`、`%LOCALAPPDATA%\Cubays\runtime\` |
| Terminal のブラウザーデータ（Terminal Mod を使う場合のみ） | `%LOCALAPPDATA%\Cubays\webview2\` |
| プロジェクトと一緒に移動する、プロジェクトごとのデータ | `<project folder>\Cubays\`（Mod が共有データを保存する場合にのみ作成されます） |
| アンインストーラー | `C:\Program Files\Cubays\` と *Apps* の項目 |

Cubays はこれ以外のレジストリ値、スケジュールされたタスク、ショートカット、環境変数を書き込まず、Cubase 自体の設定も編集しません。Cubays のコマンドに割り当てたキーは、Cubase 自身が `Key Commands.xml` に保存します。

## Mod

**Settings > Mods > Install .zip** で Mod をインストールするか、Mod のフォルダーを `%APPDATA%\Cubays\mods\` に展開します。公式 Mod（それぞれ独自のリポジトリーとリリース用の `.zip` があります）：

- [Cuantify](https://github.com/Cubays/cubays-cuantify)
- [Currentern](https://github.com/Cubays/cubays-currentern)
- [Custom](https://github.com/Cubays/cubays-custom)
- [Insert Rack](https://github.com/Cubays/cubays-insert-rack)
- [Terminal](https://github.com/Cubays/cubays-terminal)
- [VST History](https://github.com/Cubays/cubays-vst-history)

独自の Mod を作るには、[docs/MODS.md](docs/MODS.md) を読んでください。最小の Mod は、`CubaysModMain` をエクスポートする DLL と `mod.json` からなり、MIT ライセンスのヘッダー `sdk/include/cubays/cubays.h` に対して書かれます。提案、プルリクエスト、コミュニティ Mod のルールは [CONTRIBUTING.ja.md](CONTRIBUTING.ja.md) にあります。

初めて Mod を作るなら、Mod テンプレートの[入門ガイド](https://github.com/Cubays/cubays-mod-template/blob/main/GETTING-STARTED.ja.md)が、テンプレートから自分の Mod が Cubase で読み込まれるまでを案内します。

## ソースからのビルド

Windows x64、「Desktop development with C++」ワークロード（日本語版では「C++ によるデスクトップ開発」。MSVC x64、Windows SDK 10.0.22621.0 以降、CMake 3.21 以降）を含む Visual Studio 2022（または Build Tools）、git が必要です。Cubays は Cubase の C++ ABI を共有するため、MSVC x64 でビルドする必要があります。

```
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

VST 3 のインターフェースヘッダー（Steinberg の [vst3_pluginterfaces](https://github.com/steinbergmedia/vst3_pluginterfaces)、MIT）は、このリポジトリーには含まれていません。最初の configure で git を使って `build\` にダウンロードされるため（固定コミット `4f547e8`、タグ `v3.8.1_build_84`）、一度だけネットワーク接続が必要です。オフラインの場合：手元にあるコピーを使うには、`-DVST3_PLUGINTERFACES_DIR=<folder that contains pluginterfaces\>` を渡します。

出力は `dist\` に入ります：`SharedComponents\Cubays.dll`、`runtime\CubaysCore.dll`、`runtime\ui\ui.dll`、ライセンス。オフラインのセルフテスト（`build\cubays-*-selftest.exe`）はビルドのたびに実行され、チェックが 1 つでも失敗するとビルドが失敗します。

`dist\` からセットアッププログラムを作るには、[Inno Setup 6](https://jrsoftware.org/isinfo.php) をインストールし（`winget install JRSoftware.InnoSetup`）、次を実行します。

```
powershell -ExecutionPolicy Bypass -File installer\build-installer.ps1
```

これで `installer\out\Cubays-Setup-1.2.1.exe` が作成されます。セットアップのスイッチについては、`installer\cubays.iss` を参照してください。

構成：`loader\stub`（コンポーネント）、`loader\src`（コア：シンボルテーブル、フック、ゾーン、キャンバス、Mod ホスト）、`loader\ui`（Settings > Mods ページ）、`sdk`（Mod SDK のヘッダー）、`cmake\CubaysMod.cmake`（Mod の共通ビルドルール）、`third_party`（MinHook と miniz。それぞれのライセンス付き）、`installer`、`scripts`。

## ライセンス

Cubays は非営利のオープンソースプロジェクトです。

- コアと公式 Mod：**GPLv3**（[LICENSE](LICENSE) を参照）に加え、[LICENSE-EXCEPTION](LICENSE-EXCEPTION) の追加の許可があります。SDK だけを通じて Cubays とやり取りする Mod は派生物ではなく、どのライセンスでも使えます。Steinberg Cubase の中で Cubays を使うことは、ライセンスの範囲内です。
- Mod SDK（`sdk/`、ヘッダー `cubays.h`）：**MIT**（[sdk/LICENSE](sdk/LICENSE) を参照）。
- `third_party/` の MinHook と miniz、およびビルド時にダウンロードされる VST 3 のインターフェースヘッダーは、それぞれのライセンスに従います。これらは [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) に記載され、バイナリと一緒にインストールされます。

変更履歴：[CHANGELOG.ja.md](CHANGELOG.ja.md)。ロードマップ：[ROADMAP.ja.md](ROADMAP.ja.md)。
