/* side.h - data shown in the side columns, platform independent.
 * Only parsing lives here; the frontend finds and reads the files. See docs/layout.md. */
#ifndef SIDE_H
#define SIDE_H

#include <stddef.h>

typedef struct {
	int ok;           /* 1 when this window was found */
	double pct;       /* used, 0..100 */
	long long resets; /* unix seconds, 0 when unknown */
	int minutes;      /* window length */
} Limit;

typedef struct {
	Limit l[2]; /* [0] the shorter window, [1] the longer one */
} Usage;

/* ~/.claude/statusline-last.json: rate_limits.five_hour / seven_day. Returns the number of windows found */
int side_claude_usage(const char *json, Usage *u);

/* a Codex session log (jsonl): the last rate_limits with primary / secondary. Returns the number found */
int side_codex_usage(const char *text, Usage *u);

/* contents of .git/HEAD -> branch name, or the first 7 hex digits when detached. Returns 1 on success */
int side_git_branch(const char *head, char *out, size_t n);

/* contents of a .git file in a worktree ("gitdir: <path>") -> path. Returns 1 on success */
int side_gitdir(const char *dotgit, char *out, size_t n);

/* window length as a short UTF-8 label: 300 -> "5時間", 10080 -> "7日" */
void side_window_label(int minutes, char *out, size_t n);

/* ---------- AI memo: what a Claude Code or Codex session log says ---------- */

enum { MEMO_THINK = 1, MEMO_TEXT, MEMO_TOOL, MEMO_FAIL };

/* kind: MEMO_*; when: unix seconds (0 if unknown); name: tool name (MEMO_TOOL / MEMO_FAIL), else "";
 * text: the thought or message (MEMO_THINK / MEMO_TEXT) or the tool's target such as a file name */
typedef void (*MemoFn)(void *ud, int kind, long long when, const char *name, const char *text);

typedef struct {
	char id[16][72], name[16][40]; /* recent tool call ids, to name a failure */
	int next;
} MemoState;

/* one line (NUL terminated) of a session log. Calls fn for each event; returns how many */
int side_memo_line(const char *line, MemoState *st, MemoFn fn, void *ud);

/* the cwd in a Codex session log's session_meta line. Returns 1 when found */
int side_codex_cwd(const char *text, char *out, size_t n);

/* "2026-11-29T15:42:00.123Z" -> unix seconds, 0 when it does not parse */
long long side_iso_time(const char *s);

/* ---------- the folder the shell is in ---------- */

/* "/c/Users/a", "C:/Users/a/", "/cygdrive/c/x" -> "C:\Users\a". Returns 0 for paths only the shell
 * can resolve (/usr/...) */
int side_win_path(const char *p, char *out, size_t n);

/* OSC 7 ("file://host/c/Users/a%20b") or OSC 9;9 (a path) -> Windows path. Returns 1 on success */
int side_osc_cwd(const char *s, char *out, size_t n);

/* Git Bash's window title "MINGW64:/c/Users/a" -> "C:\Users\a". Returns 1 on success */
int side_title_cwd(const char *title, char *out, size_t n);

#endif
