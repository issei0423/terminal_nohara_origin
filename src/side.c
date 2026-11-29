/* side.c - parsing for the side columns (usage limits, git branch). See side.h */
#include "side.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- a tiny JSON walker: enough to pick numbers out of known objects ---------- */

static const char *ws(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
	return p;
}

/* p at '"': returns the position after the closing quote */
static const char *skipstr(const char *p)
{
	for (p++; *p && *p != '"'; p++)
		if (*p == '\\' && p[1]) p++;
	return *p ? p + 1 : p;
}

/* p at '{': value of "key" among this object's own members, or NULL */
static const char *jkey(const char *p, const char *key)
{
	size_t kl = strlen(key);
	int depth = 0;
	for (; *p; p++) {
		if (*p == '"') {
			const char *s = p + 1, *e = skipstr(p);
			if (depth == 1 && (size_t)(e - 1 - s) == kl && !memcmp(s, key, kl)) {
				const char *v = ws(e);
				if (*v == ':') return ws(v + 1);
			}
			p = e - 1;
		} else if (*p == '{' || *p == '[') {
			depth++;
		} else if (*p == '}' || *p == ']') {
			if (--depth == 0) return NULL;
		}
	}
	return NULL;
}

static int jnum(const char *obj, const char *key, double *out)
{
	const char *v = jkey(obj, key);
	char *end;
	if (!v || !((*v >= '0' && *v <= '9') || *v == '-')) return 0;
	*out = strtod(v, &end);
	return end != v;
}

static int limit(const char *obj, const char *pctkey, int minutes, Limit *l)
{
	double pct, t = 0, m = minutes;
	memset(l, 0, sizeof *l);
	if (!obj || *obj != '{' || !jnum(obj, pctkey, &pct)) return 0;
	jnum(obj, "resets_at", &t);
	jnum(obj, "window_minutes", &m);
	l->ok = 1;
	l->pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
	l->resets = (long long)t;
	l->minutes = (int)m;
	return 1;
}

int side_claude_usage(const char *json, Usage *u)
{
	memset(u, 0, sizeof *u);
	const char *root = ws(json), *rl;
	if (*root != '{' || !(rl = jkey(root, "rate_limits")) || *rl != '{') return 0;
	return limit(jkey(rl, "five_hour"), "used_percentage", 300, &u->l[0]) +
	       limit(jkey(rl, "seven_day"), "used_percentage", 10080, &u->l[1]);
}

int side_codex_usage(const char *text, Usage *u)
{
	static const char tag[] = "\"rate_limits\"";
	int best = 0;
	memset(u, 0, sizeof *u);
	for (const char *p = text; (p = strstr(p, tag)) != NULL; p += sizeof tag - 1) {
		const char *v = ws(p + sizeof tag - 1);
		if (*v != ':' || *(v = ws(v + 1)) != '{') continue;
		Usage t;
		memset(&t, 0, sizeof t);
		int n = limit(jkey(v, "primary"), "used_percent", 0, &t.l[0]) +
		        limit(jkey(v, "secondary"), "used_percent", 0, &t.l[1]);
		if (n) { *u = t; best = n; } /* keep the last one that has numbers */
	}
	/* shorter window first */
	if (u->l[0].ok && u->l[1].ok && u->l[1].minutes < u->l[0].minutes) {
		Limit s = u->l[0]; u->l[0] = u->l[1]; u->l[1] = s;
	}
	return best;
}

/* ---------- git ---------- */

static void copyline(const char *s, char *out, size_t n)
{
	size_t k = 0;
	while (s[k] && s[k] != '\r' && s[k] != '\n' && k + 1 < n) { out[k] = s[k]; k++; }
	while (k > 0 && (out[k - 1] == ' ' || out[k - 1] == '\t')) k--;
	out[k] = 0;
}

int side_git_branch(const char *head, char *out, size_t n)
{
	if (!n) return 0;
	out[0] = 0;
	head = ws(head);
	if (!strncmp(head, "ref:", 4)) {
		const char *r = ws(head + 4);
		if (!strncmp(r, "refs/heads/", 11)) r += 11;
		copyline(r, out, n);
		return out[0] != 0;
	}
	size_t k = 0;
	while (k < 7 && k + 1 < n && ((head[k] >= '0' && head[k] <= '9') || (head[k] >= 'a' && head[k] <= 'f'))) {
		out[k] = head[k];
		k++;
	}
	out[k] = 0;
	return k == 7;
}

int side_gitdir(const char *dotgit, char *out, size_t n)
{
	if (!n) return 0;
	out[0] = 0;
	dotgit = ws(dotgit);
	if (strncmp(dotgit, "gitdir:", 7)) return 0;
	copyline(ws(dotgit + 7), out, n);
	return out[0] != 0;
}

void side_window_label(int minutes, char *out, size_t n)
{
	if (minutes > 0 && minutes % 1440 == 0) snprintf(out, n, "%d日", minutes / 1440);
	else if (minutes > 0 && minutes % 60 == 0) snprintf(out, n, "%d時間", minutes / 60);
	else if (minutes > 0) snprintf(out, n, "%d分", minutes);
	else snprintf(out, n, "?");
}
