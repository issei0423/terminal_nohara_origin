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

/* ---------- more JSON: any value, arrays, strings ---------- */

/* the position after the value at p */
static const char *jskip(const char *p)
{
	p = ws(p);
	if (*p == '"') return skipstr(p);
	if (*p == '{' || *p == '[') {
		int depth = 0;
		for (; *p; p++) {
			if (*p == '"') { p = skipstr(p) - 1; continue; }
			if (*p == '{' || *p == '[') depth++;
			else if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
		}
		return p;
	}
	while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') p++;
	return p;
}

/* arr at '[': the next element after *it (NULL for the first), or NULL at the end */
static const char *jnext(const char *arr, const char **it)
{
	const char *p;
	if (!*it) {
		p = ws(arr + 1);
	} else {
		p = ws(jskip(*it));
		if (*p != ',') return NULL;
		p = ws(p + 1);
	}
	if (!*p || *p == ']') return NULL;
	return *it = p;
}

/* is the value at v the string s? */
static int jeq(const char *v, const char *s)
{
	size_t n = strlen(s);
	return v && *v == '"' && !strncmp(v + 1, s, n) && v[n + 1] == '"';
}

static int hex4(const char *p, unsigned *out)
{
	unsigned v = 0;
	for (int i = 0; i < 4; i++) {
		char c = p[i];
		v <<= 4;
		if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
		else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
		else return 0;
	}
	*out = v;
	return 1;
}

static char *put_utf8(char *q, unsigned cp)
{
	if (cp < 0x80) { *q++ = (char)cp; }
	else if (cp < 0x800) { *q++ = (char)(0xc0 | cp >> 6); *q++ = (char)(0x80 | (cp & 63)); }
	else if (cp < 0x10000) { *q++ = (char)(0xe0 | cp >> 12); *q++ = (char)(0x80 | (cp >> 6 & 63)); *q++ = (char)(0x80 | (cp & 63)); }
	else { *q++ = (char)(0xf0 | cp >> 18); *q++ = (char)(0x80 | (cp >> 12 & 63)); *q++ = (char)(0x80 | (cp >> 6 & 63)); *q++ = (char)(0x80 | (cp & 63)); }
	return q;
}

/* the string at v, unescaped, malloc'd. NULL when v is not a string */
static char *jstrdup(const char *v)
{
	if (!v || *v != '"') return NULL;
	char *o = malloc((size_t)(skipstr(v) - v) + 4), *q = o;
	if (!o) return NULL;
	for (const char *p = v + 1; *p && *p != '"'; p++) {
		if (*p != '\\' || !p[1]) { *q++ = *p; continue; }
		switch (*++p) {
		case 'n': *q++ = '\n'; break;
		case 't': *q++ = '\t'; break;
		case 'r': *q++ = '\r'; break;
		case 'b': case 'f': *q++ = ' '; break;
		case 'u': {
			unsigned cp, lo;
			if (!hex4(p + 1, &cp)) { *q++ = 'u'; break; }
			p += 4;
			if (cp >= 0xd800 && cp < 0xdc00 && p[1] == '\\' && p[2] == 'u' && hex4(p + 3, &lo) && lo >= 0xdc00 && lo < 0xe000) {
				cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
				p += 6;
			} else if (cp >= 0xd800 && cp < 0xe000) {
				cp = 0xfffd; /* a lone surrogate */
			}
			q = put_utf8(q, cp);
			break;
		}
		default: *q++ = *p; /* \" \\ \/ */
		}
	}
	*q = 0;
	return o;
}

/* ---------- time ---------- */

long long side_iso_time(const char *s)
{
	int y, mo, d, h, mi, sec;
	if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &sec) != 6) return 0;
	if (mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
	/* days from 1970-01-01 (Howard Hinnant's days_from_civil) */
	y -= mo <= 2;
	long long era = (y >= 0 ? y : y - 399) / 400;
	unsigned yoe = (unsigned)(y - era * 400);
	unsigned doy = (unsigned)((153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1);
	unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	long long days = era * 146097 + (long long)doe - 719468;
	return days * 86400 + h * 3600 + mi * 60 + sec;
}

/* ---------- AI memo ---------- */

static int blank(const char *s)
{
	for (; s && *s; s++)
		if (*s != ' ' && *s != '\n' && *s != '\r' && *s != '\t') return 0;
	return 1;
}

/* the first line of s, trimmed, into out */
static void firstline(const char *s, char *out, size_t n)
{
	while (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t') s++;
	copyline(s, out, n);
}

/* what a tool works on, from its input object: a description, a file name, a pattern, a command ... */
static void tool_target(const char *input, char *out, size_t n)
{
	static const char *const keys[] = { "description", "file_path", "path", "notebook_path", "pattern", "command",
	                                    "cmd", "url", "query", "skill", "task_name", "subject", "prompt", NULL };
	out[0] = 0;
	if (!input || *input != '{') return;
	for (int i = 0; keys[i]; i++) {
		const char *v = jkey(input, keys[i]);
		char *s = NULL;
		if (v && *v == '[') { /* a command as a list: ["bash", "-lc", "ls"] -> the last part */
			const char *it = NULL, *e, *last = NULL;
			while ((e = jnext(v, &it)) != NULL) last = e;
			s = jstrdup(last);
		} else {
			s = jstrdup(v);
		}
		if (s && !blank(s)) {
			const char *t = s;
			if (i == 1 || i == 2 || i == 3) { /* a path: its last part */
				const char *b = strrchr(t, '/'), *c = strrchr(t, '\\');
				if (c > b) b = c;
				if (b && b[1]) t = b + 1;
			}
			firstline(t, out, n);
			free(s);
			return;
		}
		free(s);
	}
}

static void remember(MemoState *st, const char *id, const char *name)
{
	if (!st || !id) return;
	snprintf(st->id[st->next], sizeof st->id[0], "%s", id);
	snprintf(st->name[st->next], sizeof st->name[0], "%s", name);
	st->next = (st->next + 1) % 16;
}

static const char *recall(const MemoState *st, const char *id)
{
	for (int i = 0; st && id && i < 16; i++)
		if (st->id[i][0] && !strcmp(st->id[i], id)) return st->name[i];
	return "?";
}

/* "**Inspecting files**" -> "Inspecting files" (Codex reasoning summaries are bold headings) */
static void unbold(char *s)
{
	char *q = s;
	for (char *p = s; *p; p++) {
		if (p[0] == '*' && p[1] == '*') { p++; continue; }
		*q++ = *p;
	}
	*q = 0;
}

static int emit_text(MemoFn fn, void *ud, int kind, long long when, const char *v)
{
	char *s = jstrdup(v);
	int n = 0;
	if (s && !blank(s)) {
		if (kind == MEMO_THINK) unbold(s);
		char *b = s, *e = s + strlen(s);
		while (*b == '\n' || *b == '\r') b++; /* blank lines around the text */
		while (e > b && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) e--;
		*e = 0;
		fn(ud, kind, when, "", b);
		n = 1;
	}
	free(s);
	return n;
}

static int claude_line(const char *root, const char *type, long long when, MemoState *st, MemoFn fn, void *ud)
{
	const char *msg = jkey(root, "message"), *content, *it = NULL, *el;
	int n = 0;
	if (!msg || *msg != '{' || !(content = jkey(msg, "content")) || *content != '[') return 0;
	while ((el = jnext(content, &it)) != NULL) {
		if (*el != '{') continue;
		const char *t = jkey(el, "type");
		if (jeq(type, "assistant") && jeq(t, "thinking")) {
			n += emit_text(fn, ud, MEMO_THINK, when, jkey(el, "thinking"));
		} else if (jeq(type, "assistant") && jeq(t, "text")) {
			n += emit_text(fn, ud, MEMO_TEXT, when, jkey(el, "text"));
		} else if (jeq(type, "assistant") && jeq(t, "tool_use")) {
			char *name = jstrdup(jkey(el, "name")), *id = jstrdup(jkey(el, "id")), target[256];
			tool_target(jkey(el, "input"), target, sizeof target);
			if (name) { remember(st, id, name); fn(ud, MEMO_TOOL, when, name, target); n++; }
			free(name); free(id);
		} else if (jeq(type, "user") && jeq(t, "tool_result")) {
			const char *e = jkey(el, "is_error");
			if (e && !strncmp(e, "true", 4)) {
				char *id = jstrdup(jkey(el, "tool_use_id"));
				fn(ud, MEMO_FAIL, when, recall(st, id), "");
				free(id);
				n++;
			}
		}
	}
	return n;
}

static int codex_line(const char *root, long long when, MemoFn fn, void *ud)
{
	const char *p = jkey(root, "payload"), *t, *arr, *it = NULL, *el;
	int n = 0;
	if (!p || *p != '{') return 0;
	t = jkey(p, "type");
	if (jeq(t, "reasoning") && (arr = jkey(p, "summary")) && *arr == '[') {
		while ((el = jnext(arr, &it)) != NULL)
			if (*el == '{') n += emit_text(fn, ud, MEMO_THINK, when, jkey(el, "text"));
	} else if ((jeq(t, "message") && jeq(jkey(p, "role"), "assistant")) || jeq(t, "agent_message")) {
		if ((arr = jkey(p, "content")) && *arr == '[')
			while ((el = jnext(arr, &it)) != NULL)
				if (*el == '{') n += emit_text(fn, ud, MEMO_TEXT, when, jkey(el, "text"));
	} else if (jeq(t, "function_call") || jeq(t, "custom_tool_call")) {
		char *name = jstrdup(jkey(p, "name")), target[256] = "";
		if (jeq(t, "function_call")) { /* arguments is JSON inside a string */
			char *args = jstrdup(jkey(p, "arguments"));
			if (args) tool_target(ws(args), target, sizeof target);
			free(args);
		} else {
			char *in = jstrdup(jkey(p, "input"));
			if (in) firstline(in, target, sizeof target);
			free(in);
		}
		if (name) { fn(ud, MEMO_TOOL, when, name, target); n++; }
		free(name);
	}
	return n;
}

int side_memo_line(const char *line, MemoState *st, MemoFn fn, void *ud)
{
	const char *root = ws(line), *type;
	if (*root != '{' || !(type = jkey(root, "type"))) return 0;
	char *ts = jstrdup(jkey(root, "timestamp"));
	long long when = side_iso_time(ts);
	free(ts);
	if (jeq(type, "assistant") || jeq(type, "user")) return claude_line(root, type, when, st, fn, ud);
	if (jeq(type, "response_item")) return codex_line(root, when, fn, ud);
	return 0;
}

int side_codex_cwd(const char *text, char *out, size_t n)
{
	const char *root = ws(text), *p;
	if (!n) return 0;
	out[0] = 0;
	if (*root != '{' || !jeq(jkey(root, "type"), "session_meta") || !(p = jkey(root, "payload")) || *p != '{') return 0;
	char *cwd = jstrdup(jkey(p, "cwd"));
	if (cwd) snprintf(out, n, "%s", cwd);
	free(cwd);
	return out[0] != 0;
}

/* ---------- the shell's folder: OSC 7, OSC 9;9 and Git Bash's title ---------- */

int side_win_path(const char *p, char *out, size_t n)
{
	char b[1024];
	size_t k = 0;
	if (!n) return 0;
	out[0] = 0;
	if (!p) return 0;
	if (p[0] == '"') p++;
	if (p[0] == '/' && ((p[1] | 32) >= 'a' && (p[1] | 32) <= 'z') && p[2] == ':') p++; /* /C:/x (from a URI) */
	if (!strncmp(p, "/cygdrive/", 10)) p += 9;
	if (((p[0] | 32) >= 'a' && (p[0] | 32) <= 'z') && p[1] == ':') {
		b[k++] = (char)(p[0] & ~32);
		b[k++] = ':';
		p += 2;
	} else if (p[0] == '/' && ((p[1] | 32) >= 'a' && (p[1] | 32) <= 'z') && (p[2] == '/' || p[2] == 0 || p[2] == '"')) {
		b[k++] = (char)(p[1] & ~32); /* /c/Users -> C:\Users */
		b[k++] = ':';
		p += 2;
	} else if (!(p[0] == '\\' && p[1] == '\\')) {
		return 0; /* /usr/... and other paths only the shell can resolve */
	}
	for (; *p && *p != '"' && k < sizeof b - 2; p++) b[k++] = *p == '/' ? '\\' : *p;
	if (*p && *p != '"') return 0; /* too long */
	if (k == 2) b[k++] = '\\';     /* C: -> C:\ */
	while (k > 3 && b[k - 1] == '\\') k--;
	b[k] = 0;
	if (k + 1 > n) return 0;
	memcpy(out, b, k + 1);
	return 1;
}

static int hexv(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

int side_osc_cwd(const char *s, char *out, size_t n)
{
	char b[1024];
	size_t k = 0;
	if (!n) return 0;
	out[0] = 0;
	if (!s) return 0;
	if (strncmp(s, "file://", 7)) return side_win_path(s, out, n); /* OSC 9;9 gives the path itself */
	s += 7;
	while (*s && *s != '/') s++; /* the host */
	for (; *s && k < sizeof b - 1; s++) {
		int h, l;
		if (*s == '%' && (h = hexv(s[1])) >= 0 && (l = hexv(s[2])) >= 0) { b[k++] = (char)(h << 4 | l); s += 2; }
		else b[k++] = *s;
	}
	b[k] = 0;
	return side_win_path(b, out, n);
}

int side_title_cwd(const char *title, char *out, size_t n)
{
	const char *p = title;
	if (n) out[0] = 0;
	if (!p) return 0;
	while ((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')) p++;
	if (p == title || p - title > 16 || p[0] != ':' || p[1] != '/') return 0;
	return side_win_path(p + 1, out, n);
}
