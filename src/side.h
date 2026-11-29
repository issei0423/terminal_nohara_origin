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

#endif
