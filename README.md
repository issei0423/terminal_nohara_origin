# nterm

めっちゃ軽いターミナルエミュレータ。C99 で書かれていて、依存は最小限です。

| | Linux / BSD | Windows |
|---|---|---|
| フロントエンド | `src/x11.c` (Xlib + Xft) | `src/win32.c` (Win32 GDI + ConPTY) |
| 依存 | libX11, libXft, fontconfig | OS 標準 DLL のみ |
| バイナリ | 約 64KB | 約 110KB |

VT パーサと画面バッファ（`src/term.c`）は OS に依存しないので、両方で共通です。

## ビルド

### Windows (Windows 10 1809 以降)

Visual Studio（C++ ビルドツール）か MinGW-w64 のどちらかが入っていれば、`build.bat` を実行するだけでビルドできます。

```bat
build.bat          :: 見つかったコンパイラでビルド
build.bat msvc     :: Visual Studio を使う（vswhere で自動検出）
build.bat gcc      :: MinGW-w64 を使う
```

Linux からのクロスコンパイルは `make nterm.exe` でできます。
GitHub Actions（`.github/workflows/windows.yml`）では、MSVC と MinGW の両方でビルドし、
実際に cmd.exe と PowerShell を起動して、最終画面に期待した文字列（日本語を含む）が出ていることを確認しています。
そのほか、`nterm --open`（`tests/open.ps1`）、グラフのタブ（`tests/graph.ps1`）、係のグラフ（`tests/agents.ps1`）を、実際に窓を動かして確かめています（下の「Windows の画面」）。

### Linux

```sh
# Debian/Ubuntu: sudo apt install build-essential libx11-dev libxft-dev
make
./nterm
```

### macOS

今は XQuartz を入れれば X11 版が動きます（`make`）。Cocoa ネイティブ版はまだありません。

## 使い方

```
nterm [-f フォント] [-s サイズ] [-g 列x行] [-t タイトル] [-e コマンド [引数...]]
nterm --open ファイル [+行]
```

`nterm --open` は、nterm の中のシェルから打つと、そのファイルを vim で開き、真ん中（メイン）に重ねます（Windows）。
vim を閉じる（`:q`）とメインに戻ります。重ねている間も、メインのシェルや AI は止まりません。
nterm が起動するシェルには、環境変数 `NTERM_HWND`（この窓の番号）が渡され、`nterm.exe` のあるフォルダが PATH の先頭に足されます。
`--open` はファイルの絶対パス（Git Bash の `/c/...` も可）と、いまのフォルダ・行を窓へ送って終わります。nterm の外で打つと終了コード 1 です。
開くエディタは、環境変数 `NTERM_EDITOR`、無ければ `nterm.ini` の `editor=`、無ければ PATH の `vim.exe`、
それも無ければ `C:\Program Files\Git\usr\bin\vim.exe` です（コマンドの後ろに `+行 "パス"` が付きます）。
`LANG` などが無いときは、エディタにだけ `LANG=C.UTF-8` を渡します（Git の vim が日本語を文字化けさせないため）。
`NTERM_DUMP_OPEN=パス` を付けて起動すると、重ねたエディタが終わったときの最後の画面をそのファイルに書きます（`tests/open.ps1` が使います）。

### Windows の画面（IDE として）

3列：左（リポジトリ・使用量・係のグラフ・「＋ 新しい nterm」）、真ん中（AI の端末。`claude` や `codex` を動かす）、右（端末・AIメモ・グラフのタブ）。
詳しくは [docs/layout.md](docs/layout.md)、作った経緯と持ち主のテストの手順は [docs/ide-requirements.md](docs/ide-requirements.md)。

- **vim の重ね表示**：上の `nterm --open`（`editor=` で別のエディタ）
- **グラフのタブ**：VS Code の拡張 Git Graph をまねた、自前の表（Graph・Description・Date・Author・Commit）。線は 12 色のベジェ、HEAD は空き丸、ブランチ・タグは札で出し、作業中の変更は一番上の「Uncommitted Changes (N)」の行になる。行を押すとその下に詳細の帯（メッセージ全文と、変えたファイルの木）が開き、ファイルを押すと表の下に差分が出る。もう一度押すか Esc で閉じる。`.git` の変化（ブランチ名に `/` を含むものも）を見張って、ひとりでに描き直す
- **係のグラフ**：左の列の空きに、AI が出した係（Claude の Agent、Codex の子セッション）を、動いている ●・済み ✓・失敗 ✗ と経過時間で出す
- **AIメモ**：メインで動いている Claude Code か Codex の考えと使ったツールが流れる
- `NTERM_DUMP_SIDE=パス`：グラフのタブと係の一覧を、変わるたびに文字でそのファイルへ書く（`tests/graph.ps1`・`tests/agents.ps1` が使う）。`NTERM_DUMP=パス`・`NTERM_DUMP_OPEN=パス` は、終わったときの画面を書く
- `CLAUDE_CONFIG_DIR`・`CODEX_HOME` を設定すると、記録（`projects`・`sessions`）と使用量をそこから読む

### Windows の設定（nterm.ini）

`nterm.exe` と同じフォルダの `nterm.ini` を読み、`%APPDATA%\nterm\nterm.ini` があればその設定で上書きします（再ビルド不要）。
自分だけの設定（背景の絵など）は `%APPDATA%` 側に書くと、リポジトリを汚しません。
サンプルはリポジトリの `nterm.ini` にあります。フォント、日本語フォント、サイズ、行間、余白、
テーマ（`dark` / `light`）、色、透明度、3列の比率（`layout=2:6:2`）、カーソル点滅、起動するシェル（`powershell.exe`、`wsl.exe` など）を設定できます。
シェルの既定は Git Bash（Git for Windows が入っていれば。`ls` や `grep` が使えます）、無ければ PowerShell、それも無ければ cmd.exe です。

背景を透かす設定です（Windows 11）：

```ini
; すりガラス（acrylic / mica / none）。文字は透けず、背景の色の部分だけが透ける
glass=acrylic
; 背景の濃さ 0-100
glass_opacity=72
; メインの列に薄く出す絵（PNG / JPEG）。相対パスは、その ini のあるフォルダから
background_image=watermark.png
background_image_opacity=14
; 列の幅・高さの短いほうに対する大きさ（%）
background_image_size=45
; center / top-left / top-right / bottom-left / bottom-right
background_image_position=bottom-right
```

既定のフォントは Cascadia Mono（無ければ Consolas）で、日本語など足りない文字は
BIZ UDゴシック（無ければ 游ゴシック → メイリオ → MS ゴシック）で表示します。
罫線（`┌─┐`）とブロック文字（`█▀▄░▒▓`）はフォントを使わずに描画するので、行間を空けても線がきれいにつながります。

### キー操作（Windows）

| 操作 | キー |
|---|---|
| 左右の列の幅を変える | 列の境目をドラッグ |
| 右の列のタブ（端末・AIメモ・グラフ） | タブをクリック |
| 入力先を右の端末 / 真ん中へ（vim を重ねている間は vim） | クリック、または Ctrl+Shift+→ / Ctrl+Shift+← |
| コピー | 選択するだけ。Ctrl+C（選んでいるとき。選んでいなければ中断）、Ctrl+Shift+C、選んだところで右クリック |
| 貼り付け | Ctrl+V、Ctrl+Shift+V、Shift+Insert、右クリック |
| 文字サイズ | Ctrl+ホイール、Ctrl+`+` / Ctrl+`-` / Ctrl+0 |
| 透明度 | Ctrl+Shift+ホイール（`glass` のときは背景だけ。文字は濃いまま） |
| URL を開く | Ctrl+クリック |
| スクロールバック | Shift+PageUp / Shift+PageDown、ホイール |
| 単語選択 / 行選択 | ダブルクリック / トリプルクリック |

### Linux

`-f` は fontconfig 形式（例: `-f "JetBrains Mono:size=13"`）。コピーは選択（PRIMARY）と Ctrl+Shift+C、
貼り付けは Ctrl+Shift+V / Shift+Insert / 中クリック。設定は `src/config.h` を編集して再ビルドします。

## 対応している機能

- 256 色、TrueColor、太字、下線、反転、取り消し線、薄字
- 全角文字（日本語）、絵文字、罫線・ブロック文字
- 代替スクリーン（vim, less, htop など）、スクロール領域、挿入/削除
- マウスレポート（X10 / 1002 / 1003 / SGR 1006）、bracketed paste、フォーカスイベント
- カーソル形状（DECSCUSR）、ウィンドウタイトル（OSC 0/2）、パレット変更（OSC 4）
- 日本語入力（Windows は IMM、X11 は XIM）
- Windows: `nterm --open ファイル [+行]` で vim を真ん中に重ねる（閉じるとメインに戻る）
- Windows: 左・メイン・右の3列（[docs/layout.md](docs/layout.md)）。左の列にリポジトリ名・ブランチと、Claude Code・Codex の使用量（30秒ごとに読み直す）、左下に「＋ 新しい nterm」（いまのフォルダで新しいウィンドウを開く）。メインのシェルで `cd` すると、左の列・グラフ・AIメモがそのフォルダに切り替わる（OSC 7・OSC 9;9・Git Bash のタイトルから読む）。右の列に、2つ目の端末、AIメモ（Claude Code・Codex の考えと使ったツールが流れる）、Git Graph まねのコミットのグラフ（詳細の帯・差分つき）。左の列の空きに係のグラフ。ダークなタイトルバー、透明度、モニタごとの DPI スケーリング

## 意図的に入れていないもの

軽さを優先して、リガチャ、結合文字（捨てる）、画像プロトコルは入れていません。
タブはやめて、1つのウィンドウで1つのプロジェクトを扱います（左右の列の中身は [docs/layout.md](docs/layout.md)）。
