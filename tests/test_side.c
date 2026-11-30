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

	/* ~/.claude/sessions/<pid>.json: where Claude Code is now (it follows /cd) */
	CHECK(side_claude_session_cwd("{\"pid\":31888,\"sessionId\":\"x\",\"cwd\":\"C:\\\\Users\\\\a\\\\claude-task-bar\",\"kind\":\"interactive\"}",
	                              p, sizeof p) && !strcmp(p, "C:\\Users\\a\\claude-task-bar"));
	CHECK(side_claude_session_cwd(" { \"cwd\" : \"C:\\\\\\u30d5\" } ", p, sizeof p) && !strcmp(p, "C:\\\xe3\x83\x95"));
	CHECK(!side_claude_session_cwd("{\"name\":\"cwd\",\"pid\":1}", p, sizeof p)); /* a value that looks like the key */
	CHECK(!side_claude_session_cwd("{\"cwd\":\"\"}", p, sizeof p));
	CHECK(!side_claude_session_cwd("{\"cwd\":5}", p, sizeof p));
	CHECK(!side_claude_session_cwd("", p, sizeof p));
	CHECK(!side_claude_session_cwd("{\"cwd\":\"C:\\\\abcdef\"}", p, 4)); /* does not fit: no cut-off path */
}

/* ---------- agents (shapes copied from real logs; ids and paths made up) ---------- */

static void agents(void)
{
	MemoState st;
	Got g;
	const char *spawn =
		"{\"type\":\"assistant\",\"timestamp\":\"2026-11-30T01:00:00Z\",\"message\":{\"content\":["
		"{\"type\":\"tool_use\",\"id\":\"toolu_A1\",\"name\":\"Agent\",\"input\":{\"subagent_type\":\"executor\","
		"\"description\":\"Fix the parser\\nsecond line\",\"prompt\":\"long text\"},\"caller\":{\"type\":\"direct\"}}]}}";
	memset(&st, 0, sizeof st);

	/* flag off: only the old MEMO_TOOL, nothing new */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line(spawn, &st, got, &g) == 1);
	CHECK(g.n == 1 && g.kind[0] == MEMO_TOOL && !strcmp(g.name[0], "Agent") && !strcmp(g.text[0], "Fix the parser"));

	/* flag on: MEMO_AGENT too */
	memset(&st, 0, sizeof st);
	st.agents = 1;
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line(spawn, &st, got, &g) == 2);
	CHECK(g.kind[0] == MEMO_TOOL && g.kind[1] == MEMO_AGENT && !strcmp(g.name[1], "toolu_A1"));
	CHECK(!strcmp(g.text[1], "executor" MEMO_SEP "Fix the parser"));
	CHECK(g.when[1] == side_iso_time("2026-11-30T01:00:00Z"));

	/* the old name Task works too; a plain tool is not an agent */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"tool_use\",\"id\":\"toolu_T1\","
	                     "\"name\":\"Task\",\"input\":{\"subagent_type\":\"thinker\",\"description\":\"Plan\"}},"
	                     "{\"type\":\"tool_use\",\"id\":\"toolu_R1\",\"name\":\"Read\",\"input\":{\"file_path\":\"/x/a.c\"}}]}}",
	                     &st, got, &g) == 3);
	CHECK(g.kind[1] == MEMO_AGENT && !strcmp(g.text[1], "thinker" MEMO_SEP "Plan") && g.kind[2] == MEMO_TOOL);

	/* a background agent: the first result only says async_launched, no DONE */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_A1\","
	                     "\"content\":[{\"type\":\"text\",\"text\":\"Async agent launched\"}]}]},"
	                     "\"toolUseResult\":{\"isAsync\":true,\"status\":\"async_launched\",\"agentId\":\"a1\"}}",
	                     &st, got, &g) == 0);
	/* the status inside the result block works as well */
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_A1\","
	                     "\"content\":\"{\\\"status\\\":\\\"async_launched\\\"}\"}]}}", &st, got, &g) == 0);
	/* a foreground agent's result is its end */
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_T1\","
	                     "\"content\":[{\"type\":\"text\",\"text\":\"done\"}]}]},\"toolUseResult\":{\"status\":\"completed\"}}",
	                     &st, got, &g) == 1);
	CHECK(g.kind[0] == MEMO_AGENT_DONE && !strcmp(g.name[0], "toolu_T1") && !strcmp(g.text[0], "completed"));
	/* a failed one: FAIL then DONE failed */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_A1\","
	                     "\"is_error\":true,\"content\":\"boom\"}]}}", &st, got, &g) == 2);
	CHECK(g.kind[0] == MEMO_FAIL && !strcmp(g.name[0], "Agent") && g.kind[1] == MEMO_AGENT_DONE && !strcmp(g.text[1], "failed"));
	/* a result of a Read is not an agent's end */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_R1\","
	                     "\"content\":\"x\"}]}}", &st, got, &g) == 0);

	/* the notification, as a plain string content (this is how a real log has it) */
	const char *note =
		"{\"type\":\"user\",\"timestamp\":\"2026-11-30T01:05:00Z\",\"message\":{\"role\":\"user\",\"content\":"
		"\"<task-notification>\\n<task-id>b9wd59f0k</task-id>\\n<tool-use-id>toolu_A1</tool-use-id>\\n"
		"<output-file>C:\\\\Users\\\\x\\\\tasks\\\\b9wd59f0k.output</output-file>\\n<status>killed</status>\\n"
		"<summary>Background command stopped</summary>\\n</task-notification>\"}}";
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line(note, &st, got, &g) == 1);
	CHECK(g.kind[0] == MEMO_AGENT_DONE && !strcmp(g.name[0], "toolu_A1") && !strcmp(g.text[0], "killed"));
	CHECK(g.when[0] == side_iso_time("2026-11-30T01:05:00Z"));
	/* the same inside a text element, with an unknown status and two blocks */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":"
	                     "\"<task-notification><tool-use-id>toolu_1</tool-use-id><status>weird</status></task-notification>"
	                     "<task-notification><tool-use-id>toolu_2</tool-use-id><status>failed</status></task-notification>\"}]}}",
	                     &st, got, &g) == 2);
	CHECK(!strcmp(g.name[0], "toolu_1") && !strcmp(g.text[0], "completed"));
	CHECK(!strcmp(g.name[1], "toolu_2") && !strcmp(g.text[1], "failed"));
	/* no status at all: done; no id: nothing */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":\"<task-notification><tool-use-id>toolu_3</tool-use-id></task-notification>\"}}",
	                     &st, got, &g) == 1 && !strcmp(g.text[0], "completed"));
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":\"<task-notification><status>completed</status></task-notification>\"}}",
	                     &st, got, &g) == 0);
	/* flag off: notifications are ignored; a user's own words never are memo */
	memset(&st, 0, sizeof st);
	CHECK(side_memo_line(note, &st, got, &g) == 0);
	st.agents = 1;
	CHECK(side_memo_line("{\"type\":\"user\",\"message\":{\"content\":\"please fix it\"}}", &st, got, &g) == 0);

	/* the real shape of a finished background agent: queue-operation (enqueue, remove) and an attachment, not a user line */
	const char *qnote = "<task-notification>\\n<task-id>aa8b</task-id>\\n<tool-use-id>toolu_A9</tool-use-id>\\n"
	                    "<output-file>C:\\\\x\\\\aa8b.output</output-file>\\n<status>completed</status>\\n"
	                    "<summary>Agent \\\"T1\\\" finished</summary>\\n<note>fires each time</note>\\n</task-notification>";
	char qline[1200];
	snprintf(qline, sizeof qline, "{\"type\":\"queue-operation\",\"operation\":\"enqueue\",\"timestamp\":\"2026-11-30T05:43:50.214Z\","
	         "\"sessionId\":\"s\",\"content\":\"%s\"}", qnote);
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line(qline, &st, got, &g) == 1);
	CHECK(g.kind[0] == MEMO_AGENT_DONE && !strcmp(g.name[0], "toolu_A9") && !strcmp(g.text[0], "completed"));
	CHECK(g.when[0] == side_iso_time("2026-11-30T05:43:50.214Z"));
	snprintf(qline, sizeof qline, "{\"type\":\"queue-operation\",\"operation\":\"remove\",\"timestamp\":\"2026-11-30T05:44:03Z\","
	         "\"sessionId\":\"s\",\"content\":\"%s\"}", qnote);
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line(qline, &st, got, &g) == 0); /* remove repeats the enqueue */
	snprintf(qline, sizeof qline, "{\"parentUuid\":\"p\",\"isSidechain\":false,\"attachment\":{\"type\":\"queued_command\","
	         "\"prompt\":\"%s\"},\"type\":\"attachment\",\"timestamp\":\"2026-11-30T05:44:04Z\"}", qnote);
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line(qline, &st, got, &g) == 1 && !strcmp(g.name[0], "toolu_A9"));
	/* another attachment is not a notification; with the flag off nothing is read */
	CHECK(side_memo_line("{\"type\":\"attachment\",\"attachment\":{\"type\":\"hook_success\",\"content\":\"<task-notification>\"}}", &st, got, &g) == 0);
	{
		MemoState off;
		memset(&off, 0, sizeof off);
		CHECK(side_memo_line(qline, &off, got, &g) == 0);
	}

	/* Codex: spawn_agent (call_id and arguments as in a real rollout) */
	memset(&g, 0, sizeof g);
	const char *cs = "{\"timestamp\":\"2026-11-30T01:10:00Z\",\"type\":\"response_item\",\"payload\":{\"type\":\"function_call\","
	                 "\"status\":\"completed\",\"name\":\"spawn_agent\",\"namespace\":\"collaboration\","
	                 "\"arguments\":\"{\\\"task_name\\\":\\\"analyze_layout\\\",\\\"agent_type\\\":\\\"researcher\\\","
	                 "\\\"fork_turns\\\":\\\"all\\\",\\\"message\\\":\\\"look at it\\\"}\",\"call_id\":\"call_abc\"}}";
	CHECK(side_memo_line(cs, &st, got, &g) == 2);
	CHECK(g.kind[0] == MEMO_AGENT && !strcmp(g.name[0], "call_abc") && !strcmp(g.text[0], "researcher" MEMO_SEP "analyze_layout"));
	CHECK(g.kind[1] == MEMO_TOOL && !strcmp(g.name[1], "spawn_agent"));
	memset(&st, 0, sizeof st);
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line(cs, &st, got, &g) == 1 && g.kind[0] == MEMO_TOOL);
}

/* ---------- Codex: sub-agent sessions, a message logged twice, exec ---------- */

static void codex2(void)
{
	MemoState st;
	Got g;
	CodexChild c;
	memset(&st, 0, sizeof st);

	/* session_meta of a sub-agent (shape of a real rollout; ids made up) */
	const char *kid =
		"{\"timestamp\":\"2026-11-30T01:11:00.000Z\",\"type\":\"session_meta\",\"payload\":{\"id\":\"019aaaaa-0000-7000-8000-000000000002\","
		"\"forked_from_id\":\"019aaaaa-0000-7000-8000-000000000001\",\"parent_thread_id\":\"019aaaaa-0000-7000-8000-000000000001\","
		"\"timestamp\":\"2026-11-30T01:11:00.000Z\",\"cwd\":\"C:\\\\Users\\\\u\\\\proj\",\"originator\":\"Codex Desktop\","
		"\"source\":{\"subagent\":{\"thread_spawn\":{\"parent_thread_id\":\"019aaaaa-0000-7000-8000-000000000001\",\"depth\":1,"
		"\"agent_path\":\"/root/analyze_layout\",\"agent_nickname\":\"Feynman\",\"agent_role\":\"researcher\"}}},"
		"\"thread_source\":\"subagent\",\"agent_nickname\":\"Feynman\",\"agent_role\":\"researcher\",\"agent_path\":\"/root/analyze_layout\"}}\n{...";
	CHECK(side_codex_child(kid, &c) == 1 && c.child);
	CHECK(!strcmp(c.parent, "019aaaaa-0000-7000-8000-000000000001") && !strcmp(c.role, "researcher") && !strcmp(c.nick, "Feynman"));
	CHECK(!strcmp(c.path, "/root/analyze_layout"));

	/* only the nested source tells (an older shape): still a child, fields from thread_spawn */
	CHECK(side_codex_child("{\"type\":\"session_meta\",\"payload\":{\"id\":\"x\",\"source\":{\"subagent\":{\"thread_spawn\":"
	                       "{\"parent_thread_id\":\"p1\",\"agent_nickname\":\"Bohr\",\"agent_role\":\"worker\"}}}}}", &c) == 1);
	CHECK(!strcmp(c.parent, "p1") && !strcmp(c.role, "worker") && !strcmp(c.nick, "Bohr"));
	/* only thread_source */
	CHECK(side_codex_child("{\"type\":\"session_meta\",\"payload\":{\"thread_source\":\"subagent\",\"source\":\"vscode\"}}", &c) == 1);
	CHECK(c.parent[0] == 0 && c.role[0] == 0);

	/* a user's own session */
	CHECK(side_codex_child("{\"timestamp\":\"x\",\"type\":\"session_meta\",\"payload\":{\"id\":\"1\",\"cwd\":\"C:\\\\a\","
	                       "\"originator\":\"Codex Desktop\",\"source\":\"vscode\",\"thread_source\":\"user\"}}", &c) == 0);
	CHECK(!c.child && c.parent[0] == 0);
	CHECK(side_codex_child("{\"type\":\"event_msg\",\"payload\":{}}", &c) == 0);
	CHECK(side_codex_child("", &c) == 0);
	CHECK(side_codex_child("{\"type\":\"session_meta\",\"payload\":{\"source\":{\"subagent\":\"review\"}}}", &c) == 0);

	/* done: the last line is task_complete (token_count / item_completed after it do not matter) */
	const char *tc = "{\"type\":\"event_msg\",\"payload\":{\"type\":\"task_complete\",\"turn_id\":\"t\",\"last_agent_message\":\"ok\"}}\n";
	CHECK(side_codex_done(tc));
	CHECK(side_codex_done("{\"type\":\"response_item\",\"payload\":{\"type\":\"message\"}}\n"
	                      "{\"type\":\"event_msg\",\"payload\":{\"type\":\"task_complete\"}}\n"
	                      "{\"type\":\"event_msg\",\"payload\":{\"type\":\"item_completed\"}}\r\n\r\n"));
	CHECK(side_codex_done("{\"type\":\"event_msg\",\"payload\":{\"type\":\"task_complete\"}}\n"
	                      "{\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\"}}"));
	CHECK(!side_codex_done("{\"type\":\"event_msg\",\"payload\":{\"type\":\"task_complete\"}}\n"
	                       "{\"type\":\"response_item\",\"payload\":{\"type\":\"reasoning\"}}\n")); /* it went on */
	CHECK(!side_codex_done("{\"type\":\"event_msg\",\"payload\":{\"type\":\"task_started\"}}\n"));
	CHECK(!side_codex_done(""));
	CHECK(!side_codex_done("\n\n"));

	/* the same assistant words as response_item message and event_msg agent_message: shown once */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"response_item\",\"payload\":{\"type\":\"message\",\"role\":\"assistant\",\"phase\":\"final_answer\","
	                     "\"content\":[{\"type\":\"output_text\",\"text\":\"all done\"}]}}", &st, got, &g) == 1);
	CHECK(side_memo_line("{\"type\":\"event_msg\",\"payload\":{\"type\":\"agent_message\",\"message\":\"all done\",\"phase\":\"final_answer\"}}",
	                     &st, got, &g) == 0);
	CHECK(side_memo_line("{\"type\":\"event_msg\",\"payload\":{\"type\":\"agent_message\",\"content\":[{\"text\":\"all done\"}]}}",
	                     &st, got, &g) == 0);
	CHECK(g.n == 1 && g.kind[0] == MEMO_TEXT && !strcmp(g.text[0], "all done"));

	/* exec (a custom tool): the target is the first line of input */
	memset(&g, 0, sizeof g);
	CHECK(side_memo_line("{\"type\":\"response_item\",\"payload\":{\"type\":\"custom_tool_call\",\"status\":\"completed\","
	                     "\"call_id\":\"call_1\",\"name\":\"exec\",\"input\":\"\\n  const tool = ALL_TOOLS.find(x => x.ok);\\nif (tool) await go();\"}}",
	                     &st, got, &g) == 1);
	CHECK(g.kind[0] == MEMO_TOOL && !strcmp(g.name[0], "exec") && !strcmp(g.text[0], "const tool = ALL_TOOLS.find(x => x.ok);"));
}

/* ---------- the commit graph ---------- */

#define US "\x1f"

/* rows from lines; the commits stay in cm[] */
static GitCommit cm[16];
static GraphRow rw[16];

static int layout(int n, const char *const *lines)
{
	for (int i = 0; i < n; i++)
		if (!side_git_commit(lines[i], &cm[i])) return -1;
	return side_graph_layout(cm, n, rw);
}

static int has_up(const GraphRow *r, int from, int to)
{
	for (int i = 0; i < r->nup; i++)
		if (r->up[i].from == from && r->up[i].to == to) return 1;
	return 0;
}

static int has_down(const GraphRow *r, int from, int to)
{
	for (int i = 0; i < r->ndown; i++)
		if (r->down[i].from == from && r->down[i].to == to) return 1;
	return 0;
}

static void graph(void)
{
	GitCommit c;
	/* one line, all six fields; refs of every kind */
	CHECK(side_git_commit("0123456789abcdef0123456789abcdef01234567" US "aaaaaaa bbbbbbb" US
	                      "HEAD -> feat/x, origin/feat/x, origin/HEAD, tag: v1.0, fix/y" US "Fix: a, b" US "Ann Lee" US "2 hours ago\n", &c));
	CHECK(!strcmp(c.hash, "0123456789abcdef0123456789abcdef01234567") && c.nparent == 2);
	CHECK(!strcmp(c.parent[0], "aaaaaaa") && !strcmp(c.parent[1], "bbbbbbb"));
	CHECK(c.nref == 5);
	CHECK(c.ref[0].kind == REF_HEAD && !strcmp(c.ref[0].name, "feat/x"));
	CHECK(c.ref[1].kind == REF_REMOTE && !strcmp(c.ref[1].name, "origin/feat/x"));
	CHECK(c.ref[2].kind == REF_REMOTE && !strcmp(c.ref[2].name, "origin/HEAD"));
	CHECK(c.ref[3].kind == REF_TAG && !strcmp(c.ref[3].name, "v1.0"));
	CHECK(c.ref[4].kind == REF_LOCAL && !strcmp(c.ref[4].name, "fix/y"));
	CHECK(!strcmp(c.subject, "Fix: a, b") && !strcmp(c.author, "Ann Lee") && !strcmp(c.ago, "2 hours ago"));
	/* a root commit, no refs, a Japanese subject with an empty field after it */
	CHECK(side_git_commit("abcdef0" US US US "\xe3\x81\x82" US US "now", &c) && c.nparent == 0 && c.nref == 0);
	CHECK(!strcmp(c.subject, "\xe3\x81\x82") && c.author[0] == 0 && !strcmp(c.ago, "now"));
	/* a detached HEAD */
	CHECK(side_git_commit("abcdef0" US "1111111" US "HEAD" US "s" US "a" US "t", &c) && c.ref[0].kind == REF_HEAD && !strcmp(c.ref[0].name, "HEAD"));
	/* garbage */
	CHECK(!side_git_commit("", &c));
	CHECK(!side_git_commit("not a hash" US "x", &c));
	CHECK(!side_git_commit("abcdef0", &c));
	CHECK(!side_git_commit(NULL, &c));
	/* more parents than we keep: the extra are dropped */
	CHECK(side_git_commit("abcdef0" US "1111111 2222222 3333333 4444444 5555555 6666666 7777777 8888888 9999999" US US "s" US "a" US "t", &c));
	CHECK(c.nparent == GRAPH_MAXPAR);

	/* a straight line */
	const char *line1[] = {
		"aaaaaaa" US "bbbbbbb" US US "c1" US "a" US "t",
		"bbbbbbb" US "ccccccc" US US "c2" US "a" US "t",
		"ccccccc" US US US "c3" US "a" US "t",
	};
	CHECK(layout(3, line1) == 1);
	CHECK(rw[0].col == 0 && rw[0].nup == 0 && rw[0].ndown == 1 && has_down(&rw[0], 0, 0) && !rw[0].cut);
	CHECK(rw[1].col == 0 && rw[1].nup == 1 && has_up(&rw[1], 0, 0) && has_down(&rw[1], 0, 0));
	CHECK(rw[2].col == 0 && rw[2].nup == 1 && rw[2].ndown == 0 && rw[2].ncols == 1);
	CHECK(rw[0].color == rw[1].color && rw[1].color == rw[2].color);

	/* branch and merge:  M(A,F)  F(B)  A(B)  B(R)  R */
	const char *line2[] = {
		"1111111" US "aaaaaaa fffffff" US US "M" US "a" US "t",
		"fffffff" US "bbbbbbb" US US "F" US "a" US "t",
		"aaaaaaa" US "bbbbbbb" US US "A" US "a" US "t",
		"bbbbbbb" US "5555555" US US "B" US "a" US "t",
		"5555555" US US US "R" US "a" US "t",
	};
	CHECK(layout(5, line2) == 2);
	CHECK(rw[0].col == 0 && rw[0].ndown == 2 && has_down(&rw[0], 0, 0) && has_down(&rw[0], 0, 1));
	CHECK(rw[0].down[0].color == rw[0].color && rw[0].down[1].color != rw[0].color);
	CHECK(rw[1].col == 1 && rw[1].nup == 2 && has_up(&rw[1], 0, 0) && has_up(&rw[1], 1, 1));
	CHECK(rw[1].ndown == 2 && has_down(&rw[1], 0, 0) && has_down(&rw[1], 1, 1));
	CHECK(rw[1].color == rw[0].down[1].color);
	CHECK(rw[2].col == 0 && has_up(&rw[2], 0, 0) && has_up(&rw[2], 1, 1));
	CHECK(has_down(&rw[2], 0, 1) && has_down(&rw[2], 1, 1) && rw[2].ndown == 2); /* A joins F's lane to reach B */
	CHECK(rw[3].col == 1 && rw[3].nup == 1 && has_up(&rw[3], 1, 1) && has_down(&rw[3], 1, 1));
	CHECK(rw[4].col == 1 && rw[4].ndown == 0 && rw[4].ncols == 2);

	/* two branches side by side that meet at Z:  X(X2) Y(Y2) X2(Z) Y2(Z) Z */
	const char *line3[] = {
		"aaaaaa1" US "aaaaaa2" US US "X" US "a" US "t",
		"bbbbbb1" US "bbbbbb2" US US "Y" US "a" US "t",
		"aaaaaa2" US "222222a" US US "X2" US "a" US "t",
		"bbbbbb2" US "222222a" US US "Y2" US "a" US "t",
		"222222a" US US US "Z" US "a" US "t",
	};
	CHECK(layout(5, line3) == 2);
	CHECK(rw[0].col == 0 && rw[1].col == 1 && rw[0].color != rw[1].color);
	CHECK(rw[1].nup == 1 && has_up(&rw[1], 0, 0)); /* X's lane passes Y's row; Y has no line above */
	CHECK(has_down(&rw[1], 0, 0) && has_down(&rw[1], 1, 1));
	CHECK(rw[2].col == 0 && rw[3].col == 1);
	CHECK(has_down(&rw[2], 0, 0) && has_down(&rw[2], 1, 1) && rw[2].ndown == 2);
	CHECK(has_down(&rw[3], 1, 0) && has_down(&rw[3], 0, 0) && rw[3].ndown == 2); /* Y2 joins the lane Z waits in */
	CHECK(rw[4].col == 0 && has_up(&rw[4], 0, 0) && rw[4].nup == 1 && rw[4].ndown == 0);

	/* a merge commit with 3 parents:  M(A,B,C) A B C */
	const char *line4[] = {
		"aaaaaa0" US "aaaaaa1 bbbbbb1 cccccc1" US US "M" US "a" US "t",
		"aaaaaa1" US US US "A" US "a" US "t",
		"bbbbbb1" US US US "B" US "a" US "t",
		"cccccc1" US US US "C" US "a" US "t",
	};
	CHECK(layout(4, line4) == 3);
	CHECK(rw[0].col == 0 && rw[0].ndown == 3 && has_down(&rw[0], 0, 0) && has_down(&rw[0], 0, 1) && has_down(&rw[0], 0, 2));
	CHECK(rw[0].ncols == 3);
	CHECK(rw[0].down[0].color != rw[0].down[1].color && rw[0].down[1].color != rw[0].down[2].color);
	CHECK(rw[1].col == 0 && rw[1].nup == 3 && has_up(&rw[1], 0, 0) && has_up(&rw[1], 1, 1) && has_up(&rw[1], 2, 2));
	CHECK(rw[2].col == 1 && rw[3].col == 2);
	CHECK(rw[3].nup == 1 && has_up(&rw[3], 2, 2));

	/* a parent outside the list: the line stops, nothing waits for it */
	const char *line5[] = {
		"aaaaaaa" US "bbbbbbb eeeeeee" US US "A" US "a" US "t",
		"bbbbbbb" US "9999999" US US "B" US "a" US "t",
	};
	CHECK(layout(2, line5) == 1);
	CHECK(rw[0].cut && rw[0].ndown == 1 && has_down(&rw[0], 0, 0)); /* b is there, e is not */
	CHECK(rw[1].cut && rw[1].ndown == 0 && rw[1].nup == 1);

	/* a merge where the first parent is outside and the second inside */
	const char *line6[] = {
		"aaaaaaa" US "eeeeeee bbbbbbb" US US "A" US "a" US "t",
		"bbbbbbb" US US US "B" US "a" US "t",
	};
	CHECK(layout(2, line6) == 1);
	CHECK(rw[0].cut && rw[0].ndown == 1 && has_down(&rw[0], 0, 0) && rw[1].col == 0);

	/* more waiting lines than columns: no crash, columns stay in range */
	{
		static GitCommit many[GRAPH_MAXCOL + 4];
		static GraphRow mr[GRAPH_MAXCOL + 4];
		for (int i = 0; i < GRAPH_MAXCOL + 4; i++) {
			char l[128];
			snprintf(l, sizeof l, "%07x" US "%07x" US US "s" US "a" US "t", 0x100000 + i, 0x300000);
			CHECK(side_git_commit(l, &many[i]));
		}
		snprintf(many[GRAPH_MAXCOL + 3].hash, sizeof many[0].hash, "%07x", 0x300000);
		many[GRAPH_MAXCOL + 3].nparent = 0;
		int w = side_graph_layout(many, GRAPH_MAXCOL + 4, mr);
		CHECK(w <= GRAPH_MAXCOL && w >= 1);
		for (int i = 0; i < GRAPH_MAXCOL + 4; i++)
			CHECK(mr[i].col >= 0 && mr[i].col < GRAPH_MAXCOL && mr[i].nup <= GRAPH_MAXSEG && mr[i].ndown <= GRAPH_MAXSEG);
		/* the lanes use all of Git Graph's 12 colours, and never a number outside 0..11 */
		int seen[GRAPH_COLORS] = { 0 }, distinct = 0;
		for (int i = 0; i < GRAPH_MAXCOL + 4; i++) {
			CHECK(mr[i].color >= 0 && mr[i].color < GRAPH_COLORS);
			if (mr[i].color >= 0 && mr[i].color < GRAPH_COLORS && !seen[mr[i].color]++) distinct++;
		}
		CHECK(GRAPH_COLORS == 12 && distinct == 12);
	}
	CHECK(side_graph_layout(cm, 0, rw) == 0);
}

int main(void)
{
	claude();
	codex();
	git();
	labels();
	memo();
	agents();
	codex2();
	graph();
	cwds();
	if (fails) { printf("%d failed\n", fails); return 1; }
	printf("side tests passed\n");
	return 0;
}
