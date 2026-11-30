/* test_side.c - unit tests for src/side.c. Build: cc -std=c99 -Isrc tests/test_side.c src/side.c */
#include "side.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b) (fabs((a) - (b)) < 1e-9)

static void claude(void)
{
	Usage u;
	const char *j = "{\"session_id\":\"x\",\"cost\":{\"five_hour\":99},"
	                "\"rate_limits\":{\"five_hour\":{\"used_percentage\":2,\"resets_at\":1795974000},"
	                "\"seven_day\":{\"used_percentage\":41.5,\"resets_at\":1796479200}}}";
	CHECK(side_claude_usage(j, &u) == 2);
	CHECK(u.l[0].ok && NEAR(u.l[0].pct, 2) && u.l[0].resets == 1795974000 && u.l[0].minutes == 300);
	CHECK(u.l[1].ok && NEAR(u.l[1].pct, 41.5) && u.l[1].minutes == 10080);

	/* only one window, keys in another order, spaces */
	CHECK(side_claude_usage("{ \"rate_limits\" : { \"seven_day\" : { \"resets_at\": 5, \"used_percentage\": 120 } } }", &u) == 1);
	CHECK(!u.l[0].ok && u.l[1].ok && NEAR(u.l[1].pct, 100) && u.l[1].resets == 5);

	/* a string value that looks like a key must not match */
	CHECK(side_claude_usage("{\"note\":\"rate_limits\",\"x\":1}", &u) == 0);
	CHECK(side_claude_usage("{\"rate_limits\":null}", &u) == 0);
	CHECK(side_claude_usage("", &u) == 0);
	CHECK(side_claude_usage("{\"rate_limits\":{\"five_hour\":{\"used_percentage\":\"x\"}}}", &u) == 0);
}

static void codex(void)
{
	Usage u;
	const char *t =
		"{\"type\":\"event_msg\",\"payload\":{\"rate_limits\":{\"primary\":{\"used_percent\":10.0,\"window_minutes\":43200,\"resets_at\":100},\"secondary\":null}}}\n"
		"{\"type\":\"response_item\",\"payload\":{\"type\":\"reasoning\",\"summary\":[{\"text\":\"\\\"rate_limits\\\" in text\"}]}}\n"
		"{\"type\":\"event_msg\",\"payload\":{\"rate_limits\":{\"limit_id\":\"codex\",\"primary\":{\"used_percent\":15.0,\"window_minutes\":43200,\"resets_at\":1798347618},\"secondary\":null,\"credits\":{\"has_credits\":false}}}}\n"
		"{\"type\":\"event_msg\",\"payload\":{\"rate_limits\":null}}\n";
	CHECK(side_codex_usage(t, &u) == 1);
	CHECK(u.l[0].ok && NEAR(u.l[0].pct, 15) && u.l[0].minutes == 43200 && u.l[0].resets == 1798347618);
	CHECK(!u.l[1].ok);

	/* primary is the long window: shorter one goes first */
	CHECK(side_codex_usage("\"rate_limits\":{\"primary\":{\"used_percent\":3,\"window_minutes\":10080},"
	                       "\"secondary\":{\"used_percent\":50,\"window_minutes\":300}}", &u) == 2);
	CHECK(u.l[0].minutes == 300 && NEAR(u.l[0].pct, 50) && u.l[1].minutes == 10080);

	CHECK(side_codex_usage("no limits here", &u) == 0);
}

static void git(void)
{
	char b[64];
	CHECK(side_git_branch("ref: refs/heads/claude/vigilant-maxwell\n", b, sizeof b) && !strcmp(b, "claude/vigilant-maxwell"));
	CHECK(side_git_branch("ref: refs/heads/main\r\n", b, sizeof b) && !strcmp(b, "main"));
	CHECK(side_git_branch("828e6be0123456789abcdef0123456789abcdef0\n", b, sizeof b) && !strcmp(b, "828e6be"));
	CHECK(!side_git_branch("garbage", b, sizeof b));
	CHECK(side_git_branch("ref: refs/heads/a-very-long-branch-name", b, 8) && !strcmp(b, "a-very-"));
	CHECK(side_gitdir("gitdir: C:/repo/.git/worktrees/T-001\n", b, sizeof b) && !strcmp(b, "C:/repo/.git/worktrees/T-001"));
	CHECK(!side_gitdir("[core]\n", b, sizeof b));
}

static void labels(void)
{
	char b[32];
	side_window_label(300, b, sizeof b); CHECK(!strcmp(b, "5時間"));
	side_window_label(10080, b, sizeof b); CHECK(!strcmp(b, "7日"));
	side_window_label(43200, b, sizeof b); CHECK(!strcmp(b, "30日"));
	side_window_label(45, b, sizeof b); CHECK(!strcmp(b, "45分"));
	side_window_label(0, b, sizeof b); CHECK(!strcmp(b, "?"));
}

/* ---------- AI memo ---------- */

typedef struct { int n, kind[8]; long long when[8]; char name[8][40], text[8][256]; } Got;

static void got(void *ud, int kind, long long when, const char *name, const char *text)
{
	Got *g = ud;
	if (g->n >= 8) return;
	g->kind[g->n] = kind;
	g->when[g->n] = when;
	snprintf(g->name[g->n], sizeof g->name[0], "%s", name);
	snprintf(g->text[g->n], sizeof g->text[0], "%s", text);
	g->n++;
}

static void memo(void)
{
	MemoState st;
	Got g;
	memset(&st, 0, sizeof st);

	CHECK(side_iso_time("1970-01-01T00:00:00Z") == 0);
	CHECK(side_iso_time("2026-11-29T15:42:00.123Z") == 1795966920LL);
	CHECK(side_iso_time("2000-02-29T12:00:00Z") == 951825600LL);
	CHECK(side_iso_time("nonsense") == 0);

	/* Claude: thinking (with escapes and a surrogate pair), text, two tools */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"assistant\",\"timestamp\":\"2026-11-29T15:42:00Z\",\"message\":{\"content\":["
	                     "{\"type\":\"thinking\",\"thinking\":\"\\u4e00\\u884c\\u76ee\\nline \\\"two\\\" \\ud83d\\ude00\"},"
	                     "{\"type\":\"thinking\",\"thinking\":\"  \"},"
	                     "{\"type\":\"text\",\"text\":\"hello\"},"
	                     "{\"type\":\"tool_use\",\"id\":\"toolu_1\",\"name\":\"Read\",\"input\":{\"file_path\":\"C:\\\\repo\\\\src\\\\win32.c\"}},"
	                     "{\"type\":\"tool_use\",\"id\":\"toolu_2\",\"name\":\"Bash\",\"input\":{\"command\":\"git status\\ngit log\",\"description\":\"Show status\"}}"
	                     "]}}", &st, got, &g) == 4);
	CHECK(g.n == 4);
	CHECK(g.kind[0] == MEMO_THINK && !strcmp(g.text[0], "\xe4\xb8\x80\xe8\xa1\x8c\xe7\x9b\xae\nline \"two\" \xf0\x9f\x98\x80"));
	CHECK(g.when[0] == 1795966920LL);
	CHECK(g.kind[1] == MEMO_TEXT && !strcmp(g.text[1], "hello"));
	CHECK(g.kind[2] == MEMO_TOOL && !strcmp(g.name[2], "Read") && !strcmp(g.text[2], "win32.c"));
	CHECK(g.kind[3] == MEMO_TOOL && !strcmp(g.name[3], "Bash") && !strcmp(g.text[3], "Show status"));

	/* blank lines around a text are dropped */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"\\n\\n  hi\\nthere \\n\\n\"}]}}",
	                     &st, got, &g) == 1);
	CHECK(!strcmp(g.text[0], "  hi\nthere"));

	/* Claude: a failed tool result names the tool by its id; a good one says nothing */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":["
	                     "{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_1\",\"content\":\"ok\"},"
	                     "{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_2\",\"is_error\":true,\"content\":\"exit 1\"}]}}",
	                     &st, got, &g) == 1);
	CHECK(g.kind[0] == MEMO_FAIL && !strcmp(g.name[0], "Bash"));
	/* a user's own message is not a memo */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":\"please\"}}", &st, got, &g) == 0);

	/* Codex: reasoning summary (bold removed), assistant message, function call with JSON arguments */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"timestamp\":\"2026-11-29T15:42:01Z\",\"type\":\"response_item\",\"payload\":{\"type\":\"reasoning\","
	                     "\"summary\":[{\"type\":\"summary_text\",\"text\":\"**Inspecting files**\"}],\"encrypted_content\":\"x\"}}",
	                     &st, got, &g) == 1);
	CHECK(g.kind[0] == MEMO_THINK && !strcmp(g.text[0], "Inspecting files") && g.when[0] == 1795966921LL);
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"response_item\",\"payload\":{\"type\":\"function_call\",\"name\":\"shell\","
	                     "\"arguments\":\"{\\\"command\\\":[\\\"bash\\\",\\\"-lc\\\",\\\"ls -la\\\"]}\"}}", &st, got, &g) == 1);
	CHECK(g.kind[0] == MEMO_TOOL && !strcmp(g.name[0], "shell") && !strcmp(g.text[0], "ls -la"));
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"response_item\",\"payload\":{\"type\":\"message\",\"role\":\"user\","
	                     "\"content\":[{\"type\":\"input_text\",\"text\":\"secret prompt\"}]}}", &st, got, &g) == 0);
	CHECK(side_memo_line("{\"type\":\"response_item\",\"payload\":{\"type\":\"message\",\"role\":\"assistant\","
	                     "\"content\":[{\"type\":\"output_text\",\"text\":\"done\"}]}}", &st, got, &g) == 1);
	CHECK(g.kind[0] == MEMO_TEXT && !strcmp(g.text[0], "done"));

	/* other lines and broken input */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\"}}", &st, got, &g) == 0);
	CHECK(side_memo_line("{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"unterminated", &st, got, &g) <= 1);
	CHECK(side_memo_line("", &st, got, &g) == 0);

	char cwd[128];
	CHECK(side_codex_cwd("{\"timestamp\":\"x\",\"type\":\"session_meta\",\"payload\":{\"id\":\"1\",\"cwd\":\"C:\\\\Users\\\\a\\\\proj\"}}\n{...",
	                     cwd, sizeof cwd) && !strcmp(cwd, "C:\\Users\\a\\proj"));
	CHECK(!side_codex_cwd("{\"type\":\"event_msg\"}", cwd, sizeof cwd));
}

static void cwds(void)
{
	char p[256];
	CHECK(side_win_path("/c/Users/a", p, sizeof p) && !strcmp(p, "C:\\Users\\a"));
	CHECK(side_win_path("C:/Users/a/", p, sizeof p) && !strcmp(p, "C:\\Users\\a"));
	CHECK(side_win_path("/d", p, sizeof p) && !strcmp(p, "D:\\"));
	CHECK(side_win_path("/cygdrive/e/x", p, sizeof p) && !strcmp(p, "E:\\x"));
	CHECK(side_win_path("\"C:\\a b\\\"", p, sizeof p) && !strcmp(p, "C:\\a b"));
	CHECK(!side_win_path("/usr/bin", p, sizeof p));
	CHECK(!side_win_path("/c/x", p, 4));
	CHECK(side_osc_cwd("file://MSI/c/Users/a%20b", p, sizeof p) && !strcmp(p, "C:\\Users\\a b"));
	CHECK(side_osc_cwd("file:///C:/Users/a", p, sizeof p) && !strcmp(p, "C:\\Users\\a"));
	CHECK(side_osc_cwd("C:\\Users\\a", p, sizeof p) && !strcmp(p, "C:\\Users\\a"));
	CHECK(side_title_cwd("MINGW64:/c/Users/calif/terminal_nohara_origin", p, sizeof p) &&
	      !strcmp(p, "C:\\Users\\calif\\terminal_nohara_origin"));
	CHECK(side_title_cwd("MSYS:/c", p, sizeof p) && !strcmp(p, "C:\\"));
	CHECK(!side_title_cwd("MINGW64:/usr/bin", p, sizeof p));
	CHECK(!side_title_cwd("\xe2\x97\x91 graph", p, sizeof p));
	CHECK(!side_title_cwd("Claude Code", p, sizeof p));
	CHECK(!side_title_cwd(":/c/x", p, sizeof p));
}

int main(void)
{
	claude();
	codex();
	git();
	labels();
	memo();
	cwds();
	if (fails) { printf("%d failed\n", fails); return 1; }
	printf("side tests passed\n");
	return 0;
}
