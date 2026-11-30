# nterm を IDE として作り直す：要件（計画の 1.）

2026-11-30 に持ち主から聞き取った。

## 計画の全体

1. IDE として作り直す（この文書）
2. 思い通りの機能になっているか、持ち主がテストする
3. 機能を保ったまま、極限まで軽くする（Rust での書き直しを候補にする）
4. 機能を保ったまま軽くなっているか、持ち主がテストする

1. では機能を揃えるのを先にする。軽さは 3. で詰める。

## どんな IDE か

- **バイブコーディング専用。** AI が主役で、人は脇から見る。人が主にコードを書く IDE にはしない
- **基本は端末。** 編集機能は自前で作らず vim を使う

## 画面

| 場所 | 中身 |
| :-- | :-- |
| 左の列 | いまのまま残す（cd についていく一覧、左下の「＋ 新しい nterm」）。空いたところに**係のグラフ** |
| 真ん中 | AI の端末（Claude Code か Codex）を 1 つ。vim を開くと真ん中に重なり、閉じると AI に戻る |
| 右の列 | 端末（git は持ち主がここに打つ）、AIメモ（考えとツール）、git のコミットグラフ |

## 機能

### 真ん中の AI 端末
- Claude Code と Codex のどちらも動かせる。同時に動かすのは 1 セッション
- 起動したら AI がすぐ動いている必要はない（持ち主が `claude` / `codex` を打つ）

### AIメモ（右の列）
- AI の考え、使ったツール、打ったコマンドを流す
- Claude Code と Codex のどちらでも流れる
- 遅れずに流れる（数秒以内）

### 係のグラフ（左の列の空き）
- 実際に出た係（thinker・executor・verifier など）を図にする
- 係が出たら現れ、終わったら印が変わる

### git のコミットグラフ（右の列）
- **VS Code の Git Graph 拡張（mhutchie.git-graph）を真似る**（持ち主 11/30 の指示：「gitのグラフは自前のにお願いします。git log --graphだと見えずらいです」「グラフの方は完全にvs codeを真似てください」）。枝分かれの線、ブランチ名・タグを色つきで出す
- コミットを選ぶと、変えたファイルと差分が出る
- checkout などの操作はしない（git は持ち主が端末で打つ）
- AI や持ち主がコミットしたら、ひとりでに描き直す（`.git` の変化を見張る）

### 端末
- vim・Claude Code・PowerShell・Git Bash が崩れずに動く幅でよい（日本語を含む）
- スクロールの戻り・コピペ以外の飾りは削ってよい

## 作らないもの

- 自前のエディタ（vim を使う）
- 補完・定義ジャンプ・エラー表示などの言語機能（LSP）
- ファイルツリー
- git の操作画面（見るだけ）
- デバッガ
- AI セッションを同時に複数並べること

## 2. のテストで見ること（持ち主が「思い通り」と言える場面）

1. AI が考えたりツールを使ったりすると、遅れずに AIメモに流れる（Claude Code でも Codex でも）
2. 係を出すと左の列の係のグラフに現れ、終わると印が変わる
3. vim と git が崩れない（日本語を含む）

## 2. のテストの手順（持ち主へ）

**開く exe**：この worktree でビルドした `C:\Users\calif\worktrees\terminal_nohara_origin\T3\nterm.exe`（ブランチ `feat/ide`、PR は feat/glass の上）。いま使っている `C:\Users\calif\terminal_nohara_origin\nterm.exe` とは別のファイルなので、混ざらない。あなたの `%APPDATA%\nterm\nterm.ini`（すりガラスや透かしの絵）はそのまま効く。

**Windows で作り直した部分の中身は [layout.md](layout.md)**。画面が見やすいように、まず Claude Code か Codex を動かしているフォルダ（Claude の記録があるフォルダ）で起動する。

### 場面 1：AIメモに遅れず流れる

1. 記録のあるフォルダで nterm を起動し、メインで `claude`（か `codex`）を動かして、何か頼む
2. 右の列の「AIメモ」を押す
3. 見ること：上の「考え」に AI の考え（Codex は短い見出し）、下の「ツール」に `時刻 ツール名 対象` が、数秒以内に増えていく。上へスクロールして読み返している間は流れが止まり、いちばん下へ戻すとまた流れる。メインで Claude と Codex を切り替えても、いちばん新しい記録についていく

### 場面 2：係のグラフ

1. 場面 1 の AI に、係を使う仕事（例：「thinker で計画して、executor で直して」）を頼む
2. 左の列の使用量の下の「係」を見る
3. 見ること：係が出ると、種類（thinker・executor …）と説明が 1 行ずつ木の形で出て、動いている間は黄の丸、終わると緑の ✓、失敗は赤の ✗ になる。右に経過時間が出る。Codex では、子のセッションが係として出る

### 場面 3：vim と git が崩れない

1. メインのシェルで `nterm --open README.md +30`（日本語のファイルでよい）。vim が真ん中に重なる。文字化けせず、`:q` でメインに戻る
2. 右の列の「端末」で `git commit` などを打つ。右の列の「グラフ」が、ひとりでに描き直される（ブランチ名に `/` を含むものを動かしても）
3. 日本語・全角・罫線が、vim・PowerShell・Git Bash で崩れない

### Git Graph の見方（右の列の「グラフ」）

1. 表の列は `Graph | Description | Date | Author | Commit`。右の列が狭いと Date → Author → Commit の順に隠れる（列の境目をドラッグして右の列を広げると出る）
2. **行を押す** → その行の下に詳細の帯が開く（Commit・Parents・Author・Committer・Date・メッセージ全文と、変えたファイルの木。A 緑・M 黄・D 赤・R 青、`+行数 -行数`）
3. **ファイルを押す** → 表の下に、そのファイルの差分が色つきで出る
4. **Esc**（グラフを押したあとに）で、差分 → 帯の順に閉じる。同じ行をもう一度押しても帯が閉じる
5. 一番上の「Uncommitted Changes (N)」を押すと、作業中の変更のファイルが出る
6. ホイールで上下に送る

### 動かなかったとき

- `NTERM_DUMP_SIDE=C:\temp\side.txt` を付けて起動すると、グラフ・係・差分欄の中身が文字で書き出される（報告に添えてもらえると直しやすい）
- 「グラフ」に `git のリポジトリではありません` と出たら、メインのシェルでリポジトリのフォルダへ `cd` する

## 決めたこと（要件の「まだ決めていないこと」だった3つ）

2026-11-30 に決めた。

1. **Windows だけに新機能を入れる。X11 版は壊さない。** 新しい画面（3列・右のタブ・Git Graph まねの表・係のグラフ・vim の重ね表示）は `src/win32.c` だけに入れる。`src/x11.c` には手を入れず、共通部分（`src/term.c`・`src/side.c`）は OS に依存しない形を保つ。X11 版が壊れていないかは `make test` が通るかで見る。X11 版を同じ形にするかは、3. の後で決める
2. **Codex の記録の場所と形式**（実物で確かめた）：
   - 場所：`~/.codex/sessions/YYYY/MM/DD/rollout-<時刻>-<スレッドid>.jsonl`（`CODEX_HOME` で替えられる）。日付はローカル時間
   - 1 行目が `session_meta`（`payload` に `id`・`cwd`・`source`…）。この `cwd` が、そのプロジェクトのフォルダかどうかの印
   - 考え：`response_item` の `payload.type` が `reasoning` のとき、`summary[].text`（見出しのような短いまとめだけ）。発言：`payload.type` が `message`（`role` が `assistant`）。ツール：`function_call`（`arguments` は JSON の文字列）と `custom_tool_call`。使用量：`event_msg` の `token_count` の `rate_limits`
   - 係（子のセッション）：子の `session_meta` に `source.subagent.thread_spawn.parent_thread_id`（と `agent_role`・`agent_path`、`thread_source` が `subagent`）。子は親と同じ日付のフォルダに、別の rollout として出る。終わりは、最後の行が `event_msg` の `task_complete`（その後ろに `token_count` が付くことがある）。失敗を表す印は無い
   - Claude Code の係：`~/.claude/projects/<フォルダ名の英数字以外を - にしたもの>/*.jsonl` の Agent の `tool_use` が始まり。終わりは、user の行ではなく、`queue-operation`（`enqueue`）と `attachment`（`queued_command`）に出る `<task-notification>`
3. **「グラフ」タブが見えなかった原因**：すりガラス（`glass=acrylic`・`glass_opacity=50`）のとき、選んでいないタブの文字（灰色）が、透けたタブの帯に溶けて読めなかった。タブの帯をすりガラスが透かさない色にして、文字を明るくして直した。ほかに、起動したフォルダがリポジトリでないと `fatal: not a git repository` の1行だけが出ていた（直した：理由とフォルダを出す）。窓幅の上限で右の列が狭すぎる件は、この画面では起きなかったが、下限（300px）を入れた。詳しくは [layout.md](layout.md) の「グラフのタブが見えなかった原因」
