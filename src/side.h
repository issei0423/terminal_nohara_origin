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

enum { MEMO_THINK = 1, MEMO_TEXT, MEMO_TOOL, MEMO_FAIL, MEMO_AGENT, MEMO_AGENT_DONE };

/* MEMO_AGENT (only when MemoState.agents is set): an agent was started.
 *   name = its id (Claude: the tool_use id; Codex: the spawn_agent call_id),
 *   text = "<subagent_type or agent_type>" MEMO_SEP "<description or task_name>"
 * MEMO_AGENT_DONE (only when agents is set): name = the tool_use id, text = "completed" | "failed" |
 *   "killed" | "stopped". A status we do not know is reported as "completed". The id may be one that
 *   MEMO_AGENT never announced (a background shell command): ignore it then.
 * A Claude agent also still produces its MEMO_TOOL ("Agent", description), as before. */
#define MEMO_SEP ""

/* kind: MEMO_*; when: unix seconds (0 if unknown); name: tool name (MEMO_TOOL / MEMO_FAIL), else "";
 * text: the thought or message (MEMO_THINK / MEMO_TEXT) or the tool's target such as a file name */
typedef void (*MemoFn)(void *ud, int kind, long long when, const char *name, const char *text);

typedef struct {
	char id[16][72], name[16][40]; /* recent tool call ids, to name a failure */
	int next;
	int agents; /* 0: do not report MEMO_AGENT / MEMO_AGENT_DONE (a frontend that does not know them) */
} MemoState;

/* one line (NUL terminated) of a session log. Calls fn for each event; returns how many */
int side_memo_line(const char *line, MemoState *st, MemoFn fn, void *ud);

/* the cwd in a Codex session log's session_meta line. Returns 1 when found */
int side_codex_cwd(const char *text, char *out, size_t n);

/* ~/.claude/sessions/<pid>.json -> its "cwd" (Claude Code keeps it up to date, /cd included).
 * Returns 1 when found and it fits in out */
int side_claude_session_cwd(const char *json, char *out, size_t n);

/* a Codex session_meta line: is this session a sub-agent of another? child is 1 then (source.subagent.thread_spawn
 * is there, or thread_source is "subagent"). The other fields are "" when missing. Returns child */
typedef struct {
	int child;
	char parent[72]; /* parent_thread_id */
	char role[40];   /* agent_role */
	char nick[40];   /* agent_nickname */
	char path[96];   /* agent_path, "/root/<task_name>" */
} CodexChild;
int side_codex_child(const char *text, CodexChild *c);

/* a Codex session log (or its tail): did it end with task_complete? Looks at the last line, skipping the
 * token_count / item_completed lines Codex writes after it. Returns 1 when finished */
int side_codex_done(const char *text);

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

/* ---------- the commit graph: lanes for a Git Graph style drawing ---------- */

/* input: git log --all --date-order --format=%H%x1f%P%x1f%D%x1f%s%x1f%an%x1f%ar -n 1000, one line at a time */
enum { REF_HEAD = 1, REF_LOCAL, REF_REMOTE, REF_TAG };
#define GRAPH_MAXPAR 8   /* parents kept per commit (more are dropped) */
#define GRAPH_MAXREF 12  /* refs kept per commit */
#define GRAPH_MAXCOL 32  /* columns (lanes) */
#define GRAPH_COLORS 12  /* colour numbers 0..11, handed out round and round (Git Graph's 12 lane colours) */
#define GRAPH_MAXSEG 48  /* lines per half row */

typedef struct {
	char hash[72];
	char parent[GRAPH_MAXPAR][72];
	int nparent;
	struct {
		int kind;      /* REF_* */
		char name[64]; /* "HEAD -> main" gives REF_HEAD "main"; "origin/main" REF_REMOTE; "tag: v1" REF_TAG "v1" */
	} ref[GRAPH_MAXREF];
	int nref;
	char subject[200], author[48], ago[40];
} GitCommit;

/* one line -> c. A ref is REF_REMOTE when it starts with "origin/" or "upstream/" or ends with "/HEAD",
 * otherwise REF_LOCAL (the line itself does not say). Returns 1 on success, 0 when it has no hash */
int side_git_commit(const char *line, GitCommit *c);

/* A line in a row, in columns. The row is drawn between a top edge and a bottom edge with the commit's
 * dot in the middle:  up   = from column "from" on the top edge to column "to" at the dot's height
 *                     down = from column "from" at the dot's height to column "to" on the bottom edge
 * A column that only passes by has both up j->j and down j->j. A line joining the dot has "to" (up) or
 * "from" (down) equal to the dot's column. Colours are lane colours (0..GRAPH_COLORS-1). */
typedef struct { int from, to, color; } GraphSeg;

typedef struct {
	int col, color;  /* the dot */
	int ncols;       /* columns in use in this row, 1 or more: the width to reserve */
	int cut;         /* 1 when a parent is not in the list (the line ends at the dot) or lanes ran out */
	int nup, ndown;
	GraphSeg up[GRAPH_MAXSEG], down[GRAPH_MAXSEG];
} GraphRow;

/* commits c[0..n) in git's order (children before parents) -> rows[0..n). Returns the widest ncols */
int side_graph_layout(const GitCommit *c, int n, GraphRow *rows);

#endif
