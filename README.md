# nterm

めっちゃ軽いターミナルエミュレータ。C99 で書かれていて、依存は最小限です。

| | Linux / BSD | Windows |
|---|---|---|
| フロントエンド | `src/x11.c` (Xlib + Xft) | `src/win32.c` (Win32 GDI + ConPTY) |
| 依存 | libX11, libXft, fontconfig | OS 標準 DLL のみ |
| バイナリ | 約 64KB | 約 110KB |

VT パーサと画面バッファ（`src/term.c`）は OS に依存しないので、両方で共通です。

## ビルド

### Linux

```sh
# Debian/Ubuntu: sudo apt install build-essential libx11-dev libxft-dev
make
./nterm
```

### Windows (Windows 10 1809 以降)

MinGW-w64 でビルドします（MSYS2 でも、Linux からのクロスコンパイルでも可）。

```sh
make nterm.exe
```

### macOS

今は XQuartz を入れれば X11 版が動きます（`make`）。Cocoa ネイティブ版はまだありません。

## 使い方

```
nterm [-f フォント] [-g 列x行] [-t タイトル] [-e コマンド [引数...]]
```

- Linux: `-f` は fontconfig 形式（例: `-f "JetBrains Mono:size=13"`）。日本語グリフは fontconfig のフォールバックで自動的に補われます。
- Windows: `-f "MS Gothic" -s 12` のようにフォント名とポイント数を指定します。

| 操作 | キー |
|---|---|
| コピー | Ctrl+Shift+C（Linux はマウスで選択すると PRIMARY にも入る / Windows は選択するとクリップボードにコピー） |
| 貼り付け | Ctrl+Shift+V、Shift+Insert、中クリック（Windows は右クリックも） |
| スクロールバック | Shift+PageUp / Shift+PageDown、マウスホイール |
| 単語選択 / 行選択 | ダブルクリック / トリプルクリック |

設定（フォント、色、スクロールバック行数、Windows で使うシェル）は `src/config.h` を編集して再ビルドします（suckless 方式）。

## 対応している機能

- 256 色、TrueColor、太字、下線、反転、取り消し線
- 全角文字（日本語）、絵文字、DEC 罫線文字
- 代替スクリーン（vim, less, htop など）、スクロール領域、挿入/削除
- マウスレポート（X10 / 1002 / 1003 / SGR 1006）、bracketed paste、フォーカスイベント
- カーソル形状（DECSCUSR）、ウィンドウタイトル（OSC 0/2）、パレット変更（OSC 4）
- 日本語入力（X11 は XIM、Windows は IMM）

## 意図的に入れていないもの

軽さを優先して、リガチャ、合成文字（結合文字は捨てる）、画像プロトコル、タブ、
設定ファイルの実行時読み込みは入れていません。
