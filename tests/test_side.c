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

int main(void)
{
	claude();
	codex();
	git();
	labels();
	if (fails) { printf("%d failed\n", fails); return 1; }
	printf("side tests passed\n");
	return 0;
}
