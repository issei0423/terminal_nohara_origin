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

static int agents_on(const MemoState *st)
{
	return st && st->agents;
}

static int is_agent_tool(const char *name)
{
	return name && (!strcmp(name, "Agent") || !strcmp(name, "Task"));
}

/* does the text in [b, e) contain s? */
static int span_has(const char *b, const char *e, const char *s)
{
	size_t n = strlen(s);
	for (; b && e && b + n <= e; b++)
		if (!memcmp(b, s, n)) return 1;
	return 0;
}

/* "<tag>value</tag>" inside [s, end): value into out (trimmed). Returns 1 when found */
static int tag_text(const char *s, const char *end, const char *tag, char *out, size_t n)
{
	char open[48], close[48];
	snprintf(open, sizeof open, "<%s>", tag);
	snprintf(close, sizeof close, "</%s>", tag);
	out[0] = 0;
	for (const char *p = s; p && p + strlen(open) <= end; p++) {
		if (memcmp(p, open, strlen(open))) continue;
		const char *b = p + strlen(open), *e = strstr(b, close);
		if (!e || e > end) return 0;
		size_t k = (size_t)(e - b);
		if (k >= n) k = n - 1;
		memcpy(out, b, k);
		out[k] = 0;
		copyline(ws(out), out, n);
		return out[0] != 0;
	}
	return 0;
}

/* Claude Code puts "<task-notification>" blocks into a user message when a background task ends.
 * Every status ends the agent; a status we do not know counts as "completed" */
static int notifications(const char *s, long long when, MemoFn fn, void *ud)
{
	static const char open[] = "<task-notification>", close[] = "</task-notification>";
	int n = 0;
	for (const char *p = s; (p = strstr(p, open)) != NULL;) {
		const char *e = strstr(p, close);
		char id[96], status[32];
		if (!e) e = p + strlen(p);
		if (tag_text(p, e, "tool-use-id", id, sizeof id)) {
			const char *st = "completed";
			if (tag_text(p, e, "status", status, sizeof status) &&
			    (!strcmp(status, "failed") || !strcmp(status, "killed") || !strcmp(status, "stopped")))
				st = status;
			fn(ud, MEMO_AGENT_DONE, when, id, st);
			n++;
		}
		p = e;
		if (!*p) break;
		p += sizeof close - 1;
	}
	return n;
}

/* an agent's start: name = the call id, text = "<type>\x1f<description>" */
static void emit_agent(MemoFn fn, void *ud, long long when, const char *id, const char *type, const char *desc)
{
	char text[320];
	snprintf(text, sizeof text, "%s" MEMO_SEP "%s", type ? type : "", desc ? desc : "");
	fn(ud, MEMO_AGENT, when, id ? id : "", text);
}

static int claude_line(const char *root, const char *type, long long when, MemoState *st, MemoFn fn, void *ud)
{
	const char *msg = jkey(root, "message"), *content, *it = NULL, *el;
	int n = 0;
	if (!msg || *msg != '{' || !(content = jkey(msg, "content"))) return 0;
	if (*content == '"') { /* a plain string: a background task's notification arrives this way */
		if (jeq(type, "user") && agents_on(st)) {
			char *s = jstrdup(content);
			if (s) n += notifications(s, when, fn, ud);
			free(s);
		}
		return n;
	}
	if (*content != '[') return 0;
	while ((el = jnext(content, &it)) != NULL) {
		if (*el != '{') continue;
		const char *t = jkey(el, "type");
		if (jeq(type, "assistant") && jeq(t, "thinking")) {
			n += emit_text(fn, ud, MEMO_THINK, when, jkey(el, "thinking"));
		} else if (jeq(type, "assistant") && jeq(t, "text")) {
			n += emit_text(fn, ud, MEMO_TEXT, when, jkey(el, "text"));
		} else if (jeq(type, "assistant") && jeq(t, "tool_use")) {
			char *name = jstrdup(jkey(el, "name")), *id = jstrdup(jkey(el, "id")), target[256];
			const char *input = jkey(el, "input");
			tool_target(input, target, sizeof target);
			if (name) {
				remember(st, id, name);
				fn(ud, MEMO_TOOL, when, name, target);
				n++;
				if (agents_on(st) && is_agent_tool(name) && input && *input == '{') {
					char *sub = jstrdup(jkey(input, "subagent_type")), *desc = jstrdup(jkey(input, "description"));
					char d1[200];
					firstline(desc ? desc : "", d1, sizeof d1);
					emit_agent(fn, ud, when, id, sub, d1);
					free(sub); free(desc);
					n++;
				}
			}
			free(name); free(id);
		} else if (jeq(type, "user") && jeq(t, "tool_result")) {
			const char *e = jkey(el, "is_error");
			char *id = jstrdup(jkey(el, "tool_use_id"));
			const char *nm = recall(st, id);
			int failed = e && !strncmp(e, "true", 4);
			if (failed) {
				fn(ud, MEMO_FAIL, when, nm, "");
				n++;
			}
			if (agents_on(st) && id && is_agent_tool(nm)) {
				/* the first result of a background agent only says it started (async_launched) */
				const char *tr = jkey(root, "toolUseResult");
				int async = span_has(el, jskip(el), "async_launched") || (tr && span_has(tr, jskip(tr), "async_launched"));
				if (!async) {
					fn(ud, MEMO_AGENT_DONE, when, id, failed ? "failed" : "completed");
					n++;
				}
			}
			free(id);
		} else if (jeq(type, "user") && jeq(t, "text") && agents_on(st)) {
			char *s = jstrdup(jkey(el, "text"));
			if (s) n += notifications(s, when, fn, ud);
			free(s);
		}
	}
	return n;
}

/* Codex logs the assistant's words twice: a response_item "message" and an event_msg "agent_message".
 * Only the response_item is read (side_memo_line ignores event_msg), so each message shows once */
static int codex_line(const char *root, long long when, MemoState *st, MemoFn fn, void *ud)
{
	const char *p = jkey(root, "payload"), *t, *arr, *it = NULL, *el;
	int n = 0;
	if (!p || *p != '{') return 0;
	t = jkey(p, "type");
	if (jeq(t, "reasoning") && (arr = jkey(p, "summary")) && *arr == '[') {
		while ((el = jnext(arr, &it)) != NULL)
			if (*el == '{') n += emit_text(fn, ud, MEMO_THINK, when, jkey(el, "text"));
	} else if (jeq(t, "message") && jeq(jkey(p, "role"), "assistant")) {
		if ((arr = jkey(p, "content")) && *arr == '[')
			while ((el = jnext(arr, &it)) != NULL)
				if (*el == '{') n += emit_text(fn, ud, MEMO_TEXT, when, jkey(el, "text"));
	} else if (jeq(t, "function_call") || jeq(t, "custom_tool_call")) {
		char *name = jstrdup(jkey(p, "name")), target[256] = "";
		if (jeq(t, "function_call")) { /* arguments is JSON inside a string */
			char *args = jstrdup(jkey(p, "arguments"));
			if (args) tool_target(ws(args), target, sizeof target);
			if (agents_on(st) && name && !strcmp(name, "spawn_agent") && args && *ws(args) == '{') {
				char *kind = jstrdup(jkey(ws(args), "agent_type")), *task = jstrdup(jkey(ws(args), "task_name")),
				     *cid = jstrdup(jkey(p, "call_id"));
				emit_agent(fn, ud, when, cid, kind, task);
				n++;
				free(kind); free(task); free(cid);
			}
			free(args);
		} else { /* exec (code mode): the first line of the input */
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
	if (jeq(type, "response_item")) return codex_line(root, when, st, fn, ud);
	if (agents_on(st)) {
		/* In real Claude Code logs the end of a background agent is not a user message: the harness writes the
		 * "<task-notification>" as {"type":"queue-operation","operation":"enqueue","content":"<task-notification>..."}
		 * and again as {"type":"attachment","attachment":{"type":"queued_command","prompt":"<task-notification>..."}}
		 * (the "remove" operation repeats the enqueue and is skipped) */
		const char *text = NULL;
		if (jeq(type, "queue-operation") && jeq(jkey(root, "operation"), "enqueue")) {
			text = jkey(root, "content");
		} else if (jeq(type, "attachment")) {
			const char *a = jkey(root, "attachment");
			if (a && *a == '{' && jeq(jkey(a, "type"), "queued_command")) text = jkey(a, "prompt");
		}
		if (text && *text == '"') {
			char *s = jstrdup(text);
			int n = s ? notifications(s, when, fn, ud) : 0;
			free(s);
			return n;
		}
	}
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

int side_claude_session_cwd(const char *json, char *out, size_t n)
{
	const char *root = ws(json);
	if (!n) return 0;
	out[0] = 0;
	if (*root != '{') return 0;
	char *cwd = jstrdup(jkey(root, "cwd"));
	int ok = cwd && cwd[0] && strlen(cwd) < n;
	if (ok) memcpy(out, cwd, strlen(cwd) + 1);
	free(cwd);
	return ok;
}

static void str_into(const char *v, char *out, size_t n)
{
	char *s = jstrdup(v);
	if (n && out[0] == 0 && s) snprintf(out, n, "%s", s);
	free(s);
}

int side_codex_child(const char *text, CodexChild *c)
{
	const char *root = ws(text), *p, *src, *sub = NULL, *spawn = NULL;
	memset(c, 0, sizeof *c);
	if (*root != '{' || !jeq(jkey(root, "type"), "session_meta") || !(p = jkey(root, "payload")) || *p != '{') return 0;
	if ((src = jkey(p, "source")) && *src == '{' && (sub = jkey(src, "subagent")) && *sub == '{')
		spawn = jkey(sub, "thread_spawn");
	if (spawn && *spawn != '{') spawn = NULL;
	c->child = spawn != NULL || jeq(jkey(p, "thread_source"), "subagent");
	if (!c->child) return 0;
	str_into(jkey(p, "parent_thread_id"), c->parent, sizeof c->parent);
	str_into(jkey(p, "agent_role"), c->role, sizeof c->role);
	str_into(jkey(p, "agent_nickname"), c->nick, sizeof c->nick);
	str_into(jkey(p, "agent_path"), c->path, sizeof c->path);
	if (spawn) {
		str_into(jkey(spawn, "agent_path"), c->path, sizeof c->path);
		str_into(jkey(spawn, "parent_thread_id"), c->parent, sizeof c->parent);
		str_into(jkey(spawn, "agent_role"), c->role, sizeof c->role);
		str_into(jkey(spawn, "agent_nickname"), c->nick, sizeof c->nick);
	}
	return 1;
}

int side_codex_done(const char *text)
{
	size_t e = text ? strlen(text) : 0;
	for (int step = 0; step < 8 && e > 0; step++) {
		size_t b;
		while (e > 0 && (text[e - 1] == '\n' || text[e - 1] == '\r' || text[e - 1] == ' ' || text[e - 1] == '\t')) e--;
		if (!e) break;
		for (b = e; b > 0 && text[b - 1] != '\n'; b--) {}
		const char *root = ws(text + b), *p;
		if (*root == '{' && jeq(jkey(root, "type"), "event_msg") && (p = jkey(root, "payload")) && *p == '{') {
			const char *t = jkey(p, "type");
			if (jeq(t, "task_complete")) return 1;
			/* Codex writes these after task_complete, so they do not mean the work went on */
			if (jeq(t, "token_count") || jeq(t, "item_completed")) { e = b; continue; }
		}
		return 0;
	}
	return 0;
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

/* ---------- the commit graph (lanes, like VS Code's Git Graph) ---------- */

static int is_hex(const char *s, size_t n)
{
	if (n < 4) return 0;
	for (size_t i = 0; i < n; i++)
		if (hexv(s[i]) < 0) return 0;
	return 1;
}

/* the sep-separated field at *pp (up to \x1f or the end of the line), copied; moves *pp past the separator */
static int git_field(const char **pp, char *out, size_t n)
{
	const char *p = *pp, *e = p;
	while (*e && *e != '\x1f' && *e != '\n' && *e != '\r') e++;
	size_t k = (size_t)(e - p);
	if (k >= n) k = n - 1;
	memcpy(out, p, k);
	out[k] = 0;
	*pp = *e == '\x1f' ? e + 1 : e;
	return 1;
}

static void git_ref(GitCommit *c, const char *tok)
{
	int kind = REF_LOCAL;
	if (c->nref >= GRAPH_MAXREF || !*tok) return;
	if (!strncmp(tok, "HEAD -> ", 8)) { kind = REF_HEAD; tok += 8; }
	else if (!strcmp(tok, "HEAD")) kind = REF_HEAD;
	else if (!strncmp(tok, "tag: ", 5)) { kind = REF_TAG; tok += 5; }
	else if (!strncmp(tok, "origin/", 7) || !strncmp(tok, "upstream/", 9)) kind = REF_REMOTE;
	else {
		size_t k = strlen(tok);
		if (k > 5 && !strcmp(tok + k - 5, "/HEAD")) kind = REF_REMOTE;
	}
	c->ref[c->nref].kind = kind;
	snprintf(c->ref[c->nref].name, sizeof c->ref[0].name, "%s", tok);
	c->nref++;
}

int side_git_commit(const char *line, GitCommit *c)
{
	char par[GRAPH_MAXPAR * 72 + 80], refs[GRAPH_MAXREF * 72];
	const char *p = line;
	memset(c, 0, sizeof *c);
	if (!p) return 0;
	git_field(&p, c->hash, sizeof c->hash);
	if (!is_hex(c->hash, strlen(c->hash)) || *p == 0 || p[-1] != '\x1f') { c->hash[0] = 0; return 0; }
	git_field(&p, par, sizeof par);
	git_field(&p, refs, sizeof refs);
	git_field(&p, c->subject, sizeof c->subject);
	git_field(&p, c->author, sizeof c->author);
	git_field(&p, c->ago, sizeof c->ago);
	for (char *q = par; *q && c->nparent < GRAPH_MAXPAR;) {
		while (*q == ' ') q++;
		char *e = q;
		while (*e && *e != ' ') e++;
		if (e > q) {
			size_t k = (size_t)(e - q);
			if (k >= sizeof c->parent[0]) k = sizeof c->parent[0] - 1;
			memcpy(c->parent[c->nparent], q, k);
			c->parent[c->nparent++][k] = 0;
		}
		q = e;
	}
	for (char *q = refs; *q;) {
		char *e = strstr(q, ", ");
		if (e) *e = 0;
		git_ref(c, q);
		if (!e) break;
		q = e + 2;
	}
	return 1;
}

static void seg(GraphSeg *a, int *n, int from, int to, int color)
{
	if (*n >= GRAPH_MAXSEG) return;
	a[*n].from = from; a[*n].to = to; a[*n].color = color;
	(*n)++;
}

static int in_list(const GitCommit *c, int from, int n, const char *hash)
{
	for (int i = from; i < n; i++)
		if (!strcmp(c[i].hash, hash)) return 1;
	return 0;
}

int side_graph_layout(const GitCommit *c, int n, GraphRow *rows)
{
	const char *lane[GRAPH_MAXCOL] = { 0 }; /* the hash each column waits for, or NULL when free */
	int lcol[GRAPH_MAXCOL] = { 0 }, nextcolor = 0, widest = 0;
	for (int i = 0; i < n; i++) {
		GraphRow *r = &rows[i];
		const char *h = c[i].hash;
		int col = -1, top = 0, placed[GRAPH_MAXCOL] = { 0 };
		memset(r, 0, sizeof *r);
		for (int j = 0; j < GRAPH_MAXCOL; j++) {
			if (!lane[j]) continue;
			top = j + 1;
			if (col < 0 && !strcmp(lane[j], h)) col = j;
		}
		if (col < 0) { /* a branch tip: nothing waited for it */
			for (int j = 0; j < GRAPH_MAXCOL && col < 0; j++)
				if (!lane[j]) col = j;
			if (col < 0) col = GRAPH_MAXCOL - 1;
			lcol[col] = nextcolor++ % GRAPH_COLORS;
		}
		r->col = col;
		r->color = lcol[col];
		/* upper half: every waiting column comes in; those waiting for this commit end at its dot */
		for (int j = 0; j < GRAPH_MAXCOL; j++) {
			if (!lane[j]) continue;
			seg(r->up, &r->nup, j, !strcmp(lane[j], h) ? col : j, lcol[j]);
		}
		for (int j = 0; j < GRAPH_MAXCOL; j++)
			if (lane[j] && !strcmp(lane[j], h)) lane[j] = NULL;
		lane[col] = NULL;
		/* lower half: the parents */
		for (int p = 0; p < c[i].nparent; p++) {
			const char *ph = c[i].parent[p];
			int j = -1;
			if (!in_list(c, i + 1, n, ph)) { r->cut = 1; continue; } /* beyond the list: the line stops */
			for (int k = 0; k < GRAPH_MAXCOL; k++)
				if (lane[k] && !strcmp(lane[k], ph)) { j = k; break; }
			if (j >= 0) { /* another column already waits for it: join that one */
				seg(r->down, &r->ndown, col, j, lcol[j]);
				continue;
			}
			if (p == 0 && !lane[col]) {
				j = col;
			} else {
				for (int k = 0; k < GRAPH_MAXCOL && j < 0; k++)
					if (!lane[k]) j = k;
				if (j < 0) { r->cut = 1; continue; } /* out of columns */
				lcol[j] = nextcolor++ % GRAPH_COLORS;
			}
			lane[j] = ph;
			placed[j] = 1;
			seg(r->down, &r->ndown, col, j, lcol[j]);
		}
		for (int j = 0; j < GRAPH_MAXCOL; j++) {
			if (!lane[j]) continue;
			if (j + 1 > top) top = j + 1;
			if (!placed[j]) seg(r->down, &r->ndown, j, j, lcol[j]);
		}
		if (col + 1 > top) top = col + 1;
		r->ncols = top;
		if (top > widest) widest = top;
	}
	return widest;
}
