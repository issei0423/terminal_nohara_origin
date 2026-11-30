/* term.c - VT100/xterm subset emulation, independent of any window system */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "term.h"
#include "wcwidth.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(x, a, b) ((x) < (a) ? (a) : (x) > (b) ? (b) : (x))

enum { S_GROUND, S_ESC, S_CSI, S_OSC, S_STR, S_CHARSET, S_SKIP1 };

static const uint32_t defpal16[16] = {
	0x1d1f21, 0xcc6666, 0xb5bd68, 0xf0c674, 0x81a2be, 0xb294bb, 0x8abeb7, 0xc5c8c6,
	0x666666, 0xd54e53, 0xb9ca4a, 0xe7c547, 0x7aa6da, 0xc397d8, 0x70c0b1, 0xeaeaea,
};

/* DEC special graphics, 0x60..0x7e */
static const uint16_t decgfx[31] = {
	0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0x00b0, 0x00b1,
	0x2424, 0x240b, 0x2518, 0x2510, 0x250c, 0x2514, 0x253c, 0x23ba,
	0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c, 0x2524, 0x2534, 0x252c,
	0x2502, 0x2264, 0x2265, 0x03c0, 0x2260, 0x00a3, 0x00b7,
};

static void *xmalloc(size_t n)
{
	void *p = malloc(n);
	if (!p) { fputs("out of memory\n", stderr); exit(1); }
	return p;
}

static int inrange(const uint32_t (*tab)[2], int n, uint32_t cp)
{
	int lo = 0, hi = n - 1;
	if (cp < tab[0][0] || cp > tab[n - 1][1]) return 0;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (cp > tab[mid][1]) lo = mid + 1;
		else if (cp < tab[mid][0]) hi = mid - 1;
		else return 1;
	}
	return 0;
}

int term_wcwidth(uint32_t cp)
{
	if (cp < 0x300) return 1;
	if (inrange(zero_tab, sizeof zero_tab / sizeof *zero_tab, cp)) return 0;
	if (inrange(wide_tab, sizeof wide_tab / sizeof *wide_tab, cp)) return 2;
	return 1;
}

int utf8_encode(uint32_t cp, char *o)
{
	if (cp < 0x80) { o[0] = cp; return 1; }
	if (cp < 0x800) { o[0] = 0xc0 | cp >> 6; o[1] = 0x80 | (cp & 0x3f); return 2; }
	if (cp < 0x10000) {
		o[0] = 0xe0 | cp >> 12; o[1] = 0x80 | (cp >> 6 & 0x3f);
		o[2] = 0x80 | (cp & 0x3f); return 3;
	}
	o[0] = 0xf0 | cp >> 18; o[1] = 0x80 | (cp >> 12 & 0x3f);
	o[2] = 0x80 | (cp >> 6 & 0x3f); o[3] = 0x80 | (cp & 0x3f); return 4;
}

static void out(Term *t, const char *s, size_t n) { if (t->write) t->write(t->ud, s, n); }
static void outs(Term *t, const char *s) { out(t, s, strlen(s)); }

/* ---------- screen primitives ---------- */

static Cell blank(Term *t)
{
	Cell c = { ' ', t->tmpl.fg, t->tmpl.bg, 0 };
	return c;
}

static void clearcells(Term *t, Cell *c, int n)
{
	Cell b = blank(t);
	for (int i = 0; i < n; i++) c[i] = b;
}

static void dirty_rows(Term *t, int a, int b)
{
	a = MAX(a, 0); b = MIN(b, t->rows - 1);
	for (int i = a; i <= b; i++) t->dirty[i] = 1;
}

void term_dirty_all(Term *t) { dirty_rows(t, 0, t->rows - 1); }

static void sb_push(Term *t, Cell *row)
{
	if (t->sb_cap <= 0 || t->alt) return;
	SBLine *l;
	if (t->sb_len < t->sb_cap) {
		l = &t->sb[(t->sb_head + t->sb_len) % t->sb_cap];
		t->sb_len++;
		l->c = NULL;
	} else {
		l = &t->sb[t->sb_head];
		t->sb_head = (t->sb_head + 1) % t->sb_cap;
	}
	int n = t->cols;
	while (n > 0 && row[n - 1].cp == ' ' && row[n - 1].attr == 0 && row[n - 1].bg == COL_DEFBG) n--;
	free(l->c);
	l->c = n ? xmalloc(n * sizeof(Cell)) : NULL;
	if (n) memcpy(l->c, row, n * sizeof(Cell));
	l->n = n;
	if (t->scroll > 0) t->scroll = MIN(t->scroll + 1, t->sb_len);
}

static void scroll_up(Term *t, int top, int n)
{
	n = CLAMP(n, 0, t->bot - top + 1);
	for (int i = 0; i < n; i++) {
		Cell *l = t->line[top];
		if (top == 0) sb_push(t, l);
		memmove(&t->line[top], &t->line[top + 1], (t->bot - top) * sizeof(Cell *));
		t->line[t->bot] = l;
		clearcells(t, l, t->cols);
	}
	if (t->scroll > 0) term_dirty_all(t);
	else dirty_rows(t, top, t->bot);
}

static void scroll_down(Term *t, int top, int n)
{
	n = CLAMP(n, 0, t->bot - top + 1);
	for (int i = 0; i < n; i++) {
		Cell *l = t->line[t->bot];
		memmove(&t->line[top + 1], &t->line[top], (t->bot - top) * sizeof(Cell *));
		t->line[top] = l;
		clearcells(t, l, t->cols);
	}
	dirty_rows(t, top, t->bot);
}

static void moveto(Term *t, int x, int y)
{
	int miny = t->origin ? t->top : 0, maxy = t->origin ? t->bot : t->rows - 1;
	t->cx = CLAMP(x, 0, t->cols - 1);
	t->cy = CLAMP(y, miny, maxy);
	t->wrapnext = 0;
}

static void moveato(Term *t, int x, int y) { moveto(t, x, y + (t->origin ? t->top : 0)); }

static void newline(Term *t, int cr)
{
	if (t->cy == t->bot) scroll_up(t, t->top, 1);
	else if (t->cy < t->rows - 1) t->cy++;
	if (cr) t->cx = 0;
	t->wrapnext = 0;
}

static void clear_region(Term *t, int x1, int y1, int x2, int y2)
{
	for (int y = y1; y <= y2; y++) {
		int a = y == y1 ? x1 : 0, b = y == y2 ? x2 : t->cols - 1;
		a = CLAMP(a, 0, t->cols); b = CLAMP(b, -1, t->cols - 1);
		if (b >= a) clearcells(t, &t->line[y][a], b - a + 1);
		t->dirty[y] = 1;
	}
}

static void fix_wide(Term *t, int x, int y)
{
	Cell *l = t->line[y];
	if (l[x].attr & A_WDUMMY && x > 0) { l[x - 1].cp = ' '; l[x - 1].attr &= ~A_WIDE; }
	if (l[x].attr & A_WIDE && x + 1 < t->cols) { l[x + 1].cp = ' '; l[x + 1].attr &= ~A_WDUMMY; }
}

static void putcp(Term *t, uint32_t cp)
{
	int w;
	if (t->charset[t->gl] && cp >= 0x60 && cp <= 0x7e) cp = decgfx[cp - 0x60];
	w = term_wcwidth(cp);
	if (w == 0) return; /* combining marks are dropped */
	if (w > t->cols) return;

	if (t->autowrap && t->wrapnext) newline(t, 1);
	if (t->cx + w > t->cols) {
		if (t->autowrap) newline(t, 1);
		else t->cx = t->cols - w;
	}
	Cell *l = t->line[t->cy];
	if (t->insert && t->cx + w < t->cols)
		memmove(&l[t->cx + w], &l[t->cx], (t->cols - t->cx - w) * sizeof(Cell));
	fix_wide(t, t->cx, t->cy);
	if (w == 2) fix_wide(t, t->cx + 1, t->cy);

	Cell c = t->tmpl;
	c.cp = cp;
	c.attr &= ~(A_WIDE | A_WDUMMY);
	if (w == 2) {
		c.attr |= A_WIDE;
		l[t->cx] = c;
		c.cp = 0; c.attr = (c.attr & ~A_WIDE) | A_WDUMMY;
		l[t->cx + 1] = c;
	} else {
		l[t->cx] = c;
	}
	t->dirty[t->cy] = 1;
	t->lastc = cp;
	if (t->cx + w < t->cols) t->cx += w;
	else { t->cx = t->cols - 1; t->wrapnext = 1; }
}

static void save_cursor(Term *t)
{
	t->saved[t->alt].cx = t->cx;
	t->saved[t->alt].cy = t->cy;
	t->saved[t->alt].tmpl = t->tmpl;
	t->saved[t->alt].charset = t->charset[0];
}

static void restore_cursor(Term *t)
{
	t->tmpl = t->saved[t->alt].tmpl;
	t->charset[0] = t->saved[t->alt].charset;
	moveto(t, t->saved[t->alt].cx, t->saved[t->alt].cy);
}

static void swap_screen(Term *t, int alt)
{
	if (t->alt == alt) return;
	t->alt = alt;
	t->line = t->scr[alt];
	t->scroll = 0;
	t->sel = 0;
	term_dirty_all(t);
}

static void reset(Term *t)
{
	t->tmpl = (Cell){ ' ', COL_DEFFG, COL_DEFBG, 0 };
	t->top = 0; t->bot = t->rows - 1;
	t->appcursor = t->appkeypad = t->hidecursor = t->bracketpaste = 0;
	t->origin = t->insert = t->reverse = t->focusrep = 0;
	t->mouse = t->mousesgr = 0;
	t->autowrap = 1;
	t->cursorshape = CUR_BLOCK;
	t->charset[0] = t->charset[1] = t->gl = 0;
	for (int i = 0; i < t->cols; i++) t->tabs[i] = i % 8 == 0;
	for (int s = 1; s >= 0; s--) {
		t->line = t->scr[s];
		clear_region(t, 0, 0, t->cols - 1, t->rows - 1);
	}
	t->alt = 0;
	moveto(t, 0, 0);
	save_cursor(t);
	t->saved[1] = t->saved[0];
	term_dirty_all(t);
}

Term *term_new(int cols, int rows, int scrollback, TermWriteFn wr, void *ud)
{
	Term *t = calloc(1, sizeof *t);
	if (!t) return NULL;
	t->write = wr; t->ud = ud;
	t->sb_cap = scrollback;
	t->sb = scrollback > 0 ? calloc(scrollback, sizeof(SBLine)) : NULL;
	for (int i = 0; i < 16; i++) t->pal[i] = defpal16[i];
	for (int i = 0; i < 216; i++) {
		int r = i / 36, g = i / 6 % 6, b = i % 6;
		r = r ? r * 40 + 55 : 0; g = g ? g * 40 + 55 : 0; b = b ? b * 40 + 55 : 0;
		t->pal[16 + i] = r << 16 | g << 8 | b;
	}
	for (int i = 0; i < 24; i++) {
		int v = 8 + i * 10;
		t->pal[232 + i] = v << 16 | v << 8 | v;
	}
	t->deffg = 0xd8d8d8; t->defbg = 0x161719; t->curcol = 0xd8d8d8;
	t->cols = t->rows = 0;
	term_resize(t, cols, rows);
	reset(t);
	return t;
}

void term_set_colors(Term *t, const unsigned *c16, unsigned fg, unsigned bg, unsigned cursor)
{
	for (int i = 0; i < 16; i++) t->pal[i] = c16[i];
	t->deffg = fg; t->defbg = bg; t->curcol = cursor;
	term_dirty_all(t);
}

void term_free(Term *t)
{
	for (int s = 0; s < 2; s++) {
		for (int i = 0; i < t->rows; i++) free(t->scr[s][i]);
		free(t->scr[s]);
	}
	for (int i = 0; i < t->sb_len; i++) free(t->sb[(t->sb_head + i) % t->sb_cap].c);
	free(t->sb); free(t->tabs); free(t->dirty); free(t);
}

void term_resize(Term *t, int cols, int rows)
{
	cols = MAX(cols, 2); rows = MAX(rows, 1);
	if (cols == t->cols && rows == t->rows) return;

	/* keep the cursor on screen: push surplus lines of the main screen into scrollback */
	int shift = t->rows ? MAX(0, t->cy - (rows - 1)) : 0;
	if (shift && !t->alt) {
		t->bot = t->rows - 1;
		for (int i = 0; i < shift; i++) sb_push(t, t->scr[0][i]);
	}
	Cell b = { ' ', COL_DEFFG, COL_DEFBG, 0 };
	for (int s = 0; s < 2; s++) {
		Cell **nl = xmalloc(rows * sizeof(Cell *));
		int sh = (s == t->alt) ? shift : 0;
		for (int y = 0; y < rows; y++) {
			nl[y] = xmalloc(cols * sizeof(Cell));
			int oy = y + sh;
			int n = 0;
			if (t->scr[s] && oy < t->rows) {
				n = MIN(cols, t->cols);
				memcpy(nl[y], t->scr[s][oy], n * sizeof(Cell));
				if (n > 0 && nl[y][n - 1].attr & A_WIDE) { nl[y][n - 1].cp = ' '; nl[y][n - 1].attr = 0; }
			}
			for (int x = n; x < cols; x++) nl[y][x] = b;
		}
		if (t->scr[s]) {
			for (int y = 0; y < t->rows; y++) free(t->scr[s][y]);
			free(t->scr[s]);
		}
		t->scr[s] = nl;
	}
	t->line = t->scr[t->alt];
	t->cy -= shift;
	for (int s = 0; s < 2; s++) {
		t->saved[s].cy = CLAMP(t->saved[s].cy - (s == t->alt ? shift : 0), 0, rows - 1);
		t->saved[s].cx = MIN(t->saved[s].cx, cols - 1);
	}

	uint8_t *tabs = xmalloc(cols);
	for (int i = 0; i < cols; i++) tabs[i] = i < t->cols ? t->tabs[i] : i % 8 == 0;
	free(t->tabs); t->tabs = tabs;
	free(t->dirty); t->dirty = xmalloc(rows);

	t->cols = cols; t->rows = rows;
	t->top = 0; t->bot = rows - 1;
	t->cx = MIN(t->cx, cols - 1);
	t->cy = CLAMP(t->cy, 0, rows - 1);
	t->wrapnext = 0;
	t->scroll = MIN(t->scroll, t->sb_len);
	t->sel = 0;
	term_dirty_all(t);
}

/* ---------- escape sequence handling ---------- */

static int par(Term *t, int i, int def)
{
	return (i < t->npar && t->par[i] > 0) ? t->par[i] : def;
}

static uint32_t sgr_color(Term *t, int *i)
{
	int k = *i;
	if (k + 1 < t->npar && t->par[k + 1] == 5 && k + 2 < t->npar) {
		*i += 2;
		return CLAMP(t->par[k + 2], 0, 255);
	}
	if (k + 1 < t->npar && t->par[k + 1] == 2 && k + 4 < t->npar) {
		*i += 4;
		return COL_RGB | (CLAMP(t->par[k + 2], 0, 255) << 16) |
		       (CLAMP(t->par[k + 3], 0, 255) << 8) | CLAMP(t->par[k + 4], 0, 255);
	}
	*i = t->npar;
	return 0xffffffffu;
}

static void sgr(Term *t)
{
	if (t->npar == 0) t->par[t->npar++] = 0;
	for (int i = 0; i < t->npar; i++) {
		int p = t->par[i];
		uint32_t c;
		switch (p) {
		case 0: t->tmpl.attr = 0; t->tmpl.fg = COL_DEFFG; t->tmpl.bg = COL_DEFBG; break;
		case 1: t->tmpl.attr |= A_BOLD; break;
		case 2: t->tmpl.attr |= A_FAINT; break;
		case 3: t->tmpl.attr |= A_ITALIC; break;
		case 4: t->tmpl.attr |= A_UNDERLINE; break;
		case 7: t->tmpl.attr |= A_REVERSE; break;
		case 8: t->tmpl.attr |= A_INVISIBLE; break;
		case 9: t->tmpl.attr |= A_STRUCK; break;
		case 21: t->tmpl.attr |= A_UNDERLINE; break;
		case 22: t->tmpl.attr &= ~(A_BOLD | A_FAINT); break;
		case 23: t->tmpl.attr &= ~A_ITALIC; break;
		case 24: t->tmpl.attr &= ~A_UNDERLINE; break;
		case 27: t->tmpl.attr &= ~A_REVERSE; break;
		case 28: t->tmpl.attr &= ~A_INVISIBLE; break;
		case 29: t->tmpl.attr &= ~A_STRUCK; break;
		case 38: if ((c = sgr_color(t, &i)) != 0xffffffffu) t->tmpl.fg = c; break;
		case 39: t->tmpl.fg = COL_DEFFG; break;
		case 48: if ((c = sgr_color(t, &i)) != 0xffffffffu) t->tmpl.bg = c; break;
		case 49: t->tmpl.bg = COL_DEFBG; break;
		default:
			if (p >= 30 && p <= 37) t->tmpl.fg = p - 30;
			else if (p >= 40 && p <= 47) t->tmpl.bg = p - 40;
			else if (p >= 90 && p <= 97) t->tmpl.fg = p - 90 + 8;
			else if (p >= 100 && p <= 107) t->tmpl.bg = p - 100 + 8;
		}
	}
}

static void setmode(Term *t, int on)
{
	for (int i = 0; i < t->npar; i++) {
		int p = t->par[i];
		if (t->priv == '?') {
			switch (p) {
			case 1: t->appcursor = on; break;
			case 5: t->reverse = on; term_dirty_all(t); break;
			case 6: t->origin = on; moveato(t, 0, 0); break;
			case 7: t->autowrap = on; break;
			case 25: t->hidecursor = !on; break;
			case 9: case 1000: case 1002: case 1003:
				t->mouse = on ? (p == 9 ? 1000 : p) : 0; break;
			case 1006: t->mousesgr = on; break;
			case 1004: t->focusrep = on; break;
			case 2004: t->bracketpaste = on; break;
			case 1048: if (on) save_cursor(t); else restore_cursor(t); break;
			case 47: case 1047: case 1049:
				if (p == 1049 && on) save_cursor(t);
				if (on && !t->alt) {
					swap_screen(t, 1);
					if (p != 47) clear_region(t, 0, 0, t->cols - 1, t->rows - 1);
				} else if (!on && t->alt) {
					swap_screen(t, 0);
				}
				if (p == 1049 && !on) restore_cursor(t);
				break;
			}
		} else if (!t->priv) {
			if (p == 4) t->insert = on;
		}
	}
}

static void csi(Term *t, char f)
{
	int n = par(t, 0, 1);
	char buf[64];

	if (t->inter) {
		if (t->inter == ' ' && f == 'q') {
			int s = par(t, 0, 0);
			t->cursorshape = s <= 2 ? CUR_BLOCK : s <= 4 ? CUR_UNDERLINE : CUR_BAR;
			t->dirty[t->cy] = 1;
		} else if (t->inter == '!' && f == 'p') {
			int sb = t->scroll; reset(t); t->scroll = sb;
		}
		return;
	}
	if (t->priv && t->priv != '?' && f != 'c') return;

	switch (f) {
	case '@': { /* ICH */
		Cell *l = t->line[t->cy];
		n = MIN(n, t->cols - t->cx);
		memmove(&l[t->cx + n], &l[t->cx], (t->cols - t->cx - n) * sizeof(Cell));
		clearcells(t, &l[t->cx], n);
		t->dirty[t->cy] = 1;
		break;
	}
	case 'A': moveto(t, t->cx, MAX(t->cy - n, t->cy >= t->top ? t->top : 0)); break;
	case 'B': case 'e': moveto(t, t->cx, MIN(t->cy + n, t->cy <= t->bot ? t->bot : t->rows - 1)); break;
	case 'C': case 'a': moveto(t, t->cx + n, t->cy); break;
	case 'D': moveto(t, t->cx - n, t->cy); break;
	case 'E': moveto(t, 0, t->cy + n); break;
	case 'F': moveto(t, 0, t->cy - n); break;
	case 'G': case '`': moveto(t, n - 1, t->cy); break;
	case 'H': case 'f': moveato(t, par(t, 1, 1) - 1, n - 1); break;
	case 'd': moveato(t, t->cx, n - 1); break;
	case 'I': while (n-- > 0) { int x = t->cx + 1; while (x < t->cols - 1 && !t->tabs[x]) x++; t->cx = MIN(x, t->cols - 1); } break;
	case 'Z': while (n-- > 0) { int x = t->cx - 1; while (x > 0 && !t->tabs[x]) x--; t->cx = MAX(x, 0); } break;
	case 'J':
		switch (par(t, 0, 0)) {
		case 0: clear_region(t, t->cx, t->cy, t->cols - 1, t->rows - 1); break;
		case 1: clear_region(t, 0, 0, t->cx, t->cy); break;
		case 2: clear_region(t, 0, 0, t->cols - 1, t->rows - 1); break;
		case 3:
			for (int i = 0; i < t->sb_len; i++) {
				SBLine *l = &t->sb[(t->sb_head + i) % t->sb_cap];
				free(l->c); l->c = NULL; l->n = 0;
			}
			t->sb_len = t->sb_head = t->scroll = 0;
			term_dirty_all(t);
			break;
		}
		break;
	case 'K':
		switch (par(t, 0, 0)) {
		case 0: clear_region(t, t->cx, t->cy, t->cols - 1, t->cy); break;
		case 1: clear_region(t, 0, t->cy, t->cx, t->cy); break;
		case 2: clear_region(t, 0, t->cy, t->cols - 1, t->cy); break;
		}
		break;
	case 'L': if (t->cy >= t->top && t->cy <= t->bot) { scroll_down(t, t->cy, n); t->cx = 0; } break;
	case 'M': /* DL: never feeds scrollback */
		if (t->cy >= t->top && t->cy <= t->bot) {
			n = CLAMP(n, 0, t->bot - t->cy + 1);
			for (int i = 0; i < n; i++) {
				Cell *r = t->line[t->cy];
				memmove(&t->line[t->cy], &t->line[t->cy + 1], (t->bot - t->cy) * sizeof(Cell *));
				t->line[t->bot] = r;
				clearcells(t, r, t->cols);
			}
			dirty_rows(t, t->cy, t->bot);
			t->cx = 0;
		}
		break;
	case 'P': { /* DCH */
		Cell *l = t->line[t->cy];
		n = MIN(n, t->cols - t->cx);
		memmove(&l[t->cx], &l[t->cx + n], (t->cols - t->cx - n) * sizeof(Cell));
		clearcells(t, &l[t->cols - n], n);
		t->dirty[t->cy] = 1;
		break;
	}
	case 'X': clear_region(t, t->cx, t->cy, MIN(t->cx + n - 1, t->cols - 1), t->cy); break;
	case 'S': scroll_up(t, t->top, n); break;
	case 'T': scroll_down(t, t->top, n); break;
	case 'b': while (t->lastc && n-- > 0) putcp(t, t->lastc); break;
	case 'c':
		if (par(t, 0, 0) != 0) break;
		if (t->priv == '>') outs(t, "\033[>0;0;0c");
		else if (!t->priv) outs(t, "\033[?62;22c");
		break;
	case 'g':
		if (par(t, 0, 0) == 0) t->tabs[t->cx] = 0;
		else if (par(t, 0, 0) == 3) memset(t->tabs, 0, t->cols);
		break;
	case 'h': setmode(t, 1); break;
	case 'l': setmode(t, 0); break;
	case 'm': if (!t->priv) sgr(t); break;
	case 'n':
		if (par(t, 0, 0) == 5) outs(t, "\033[0n");
		else if (par(t, 0, 0) == 6) {
			snprintf(buf, sizeof buf, "\033[%s%d;%dR", t->priv ? "?" : "",
			         t->cy + 1 - (t->origin ? t->top : 0), t->cx + 1);
			outs(t, buf);
		}
		break;
	case 'r':
		if (t->priv) break;
		{
			int a = par(t, 0, 1) - 1, b = par(t, 1, t->rows) - 1;
			a = CLAMP(a, 0, t->rows - 1); b = CLAMP(b, 0, t->rows - 1);
			if (a < b) { t->top = a; t->bot = b; moveato(t, 0, 0); }
		}
		break;
	case 's': if (!t->priv) save_cursor(t); break;
	case 'u': if (!t->priv) restore_cursor(t); break;
	case 't':
		if (par(t, 0, 0) == 18) {
			snprintf(buf, sizeof buf, "\033[8;%d;%dt", t->rows, t->cols);
			outs(t, buf);
		}
		break;
	}
}

static uint32_t parse_hex(const char *s, int *ok)
{
	/* "rgb:RR/GG/BB" (1-4 digits each) or "#RRGGBB" */
	unsigned v[3] = {0};
	*ok = 0;
	if (s[0] == '#' && strlen(s) == 7) {
		*ok = 1;
		return (uint32_t)strtoul(s + 1, NULL, 16);
	}
	if (strncmp(s, "rgb:", 4)) return 0;
	s += 4;
	for (int i = 0; i < 3; i++) {
		char *e;
		unsigned long x = strtoul(s, &e, 16);
		int digits = (int)(e - s);
		if (digits < 1 || digits > 4) return 0;
		v[i] = (unsigned)(x * 255 / ((1ul << (4 * digits)) - 1));
		s = e;
		if (i < 2) { if (*s != '/') return 0; s++; }
	}
	*ok = 1;
	return v[0] << 16 | v[1] << 8 | v[2];
}

static void osc(Term *t)
{
	char *s = t->osc, *e;
	t->osc[t->nosc] = 0;
	long n = strtol(s, &e, 10);
	if (e == s) return;
	if (*e == ';') e++;
	switch (n) {
	case 0: case 2:
		snprintf(t->title, sizeof t->title, "%s", e);
		t->title_changed = 1;
		break;
	case 7: /* current directory as file://host/path */
		snprintf(t->cwd, sizeof t->cwd, "%s", e);
		t->cwd_changed = 1;
		break;
	case 9: /* ConEmu / Windows Terminal: 9;9;"path" is the current directory */
		if (e[0] == '9' && e[1] == ';') {
			snprintf(t->cwd, sizeof t->cwd, "%s", e + 2);
			t->cwd_changed = 1;
		}
		break;
	case 4: /* set palette: 4;idx;spec[;idx;spec...] */
		while (*e) {
			char *spec = strchr(e, ';');
			if (!spec) break;
			int idx = atoi(e), ok;
			spec++;
			char *next = strchr(spec, ';');
			if (next) *next = 0;
			uint32_t c = parse_hex(spec, &ok);
			if (ok && idx >= 0 && idx < 256) t->pal[idx] = c;
			if (!next) break;
			e = next + 1;
		}
		term_dirty_all(t);
		break;
	case 10: case 11: {
		char buf[64];
		if (!strcmp(e, "?")) {
			uint32_t c = n == 10 ? t->deffg : t->defbg;
			snprintf(buf, sizeof buf, "\033]%ld;rgb:%02x%02x/%02x%02x/%02x%02x\033\\", n,
			         c >> 16 & 255, c >> 16 & 255, c >> 8 & 255, c >> 8 & 255, c & 255, c & 255);
			outs(t, buf);
		}
		break;
	}
	}
}

static void esc(Term *t, unsigned char c)
{
	t->state = S_GROUND;
	switch (c) {
	case '[': t->state = S_CSI; t->npar = 0; t->par[0] = 0; t->priv = t->inter = 0; break;
	case ']': t->state = S_OSC; t->nosc = 0; break;
	case 'P': case '_': case '^': case 'X': t->state = S_STR; break;
	case '(': t->state = S_CHARSET; t->inter = 0; break;
	case ')': t->state = S_CHARSET; t->inter = 1; break;
	case '*': case '+': case '#': case '%': case ' ': t->state = S_SKIP1; break;
	case '7': save_cursor(t); break;
	case '8': restore_cursor(t); break;
	case 'D': newline(t, 0); break;
	case 'E': newline(t, 1); break;
	case 'H': t->tabs[t->cx] = 1; break;
	case 'M':
		if (t->cy == t->top) scroll_down(t, t->top, 1);
		else if (t->cy > 0) t->cy--;
		t->wrapnext = 0;
		break;
	case 'c': reset(t); break;
	case '=': t->appkeypad = 1; break;
	case '>': t->appkeypad = 0; break;
	}
}

static void control(Term *t, unsigned char c)
{
	switch (c) {
	case '\a': break;
	case '\b': if (t->cx > 0) t->cx--; t->wrapnext = 0; break;
	case '\t': { int x = t->cx + 1; while (x < t->cols - 1 && !t->tabs[x]) x++; t->cx = MIN(x, t->cols - 1); t->wrapnext = 0; break; }
	case '\n': case '\v': case '\f': newline(t, 0); break;
	case '\r': t->cx = 0; t->wrapnext = 0; break;
	case 0x0e: t->gl = 1; break;
	case 0x0f: t->gl = 0; break;
	}
}

static void handle(Term *t, uint32_t c)
{
	if (t->state == S_OSC || t->state == S_STR) {
		if (c == 7 || c == 0x9c) { /* BEL / ST terminates */
			if (t->state == S_OSC) osc(t);
			t->state = S_GROUND;
		} else if (c == 0x1b) {
			if (t->state == S_OSC) osc(t);
			t->state = S_ESC; /* ESC \ -> esc('\\') which is a no-op */
		} else if (t->state == S_OSC && t->nosc < (int)sizeof t->osc - 1) {
			char u[4];
			int k = utf8_encode(c, u);
			if (t->nosc + k < (int)sizeof t->osc - 1) { memcpy(t->osc + t->nosc, u, k); t->nosc += k; }
		}
		return;
	}
	if (c == 0x1b) { t->state = S_ESC; return; }
	if (c == 0x18 || c == 0x1a) { t->state = S_GROUND; return; }
	if (c < 0x20 || c == 0x7f) { if (c != 0x7f) control(t, c); return; }

	switch (t->state) {
	case S_GROUND: putcp(t, c); break;
	case S_ESC: esc(t, c); break;
	case S_CHARSET: t->charset[(int)t->inter] = c == '0'; t->inter = 0; t->state = S_GROUND; break;
	case S_SKIP1: t->state = S_GROUND; break;
	case S_CSI:
		if (c >= '0' && c <= '9') {
			if (t->npar == 0) t->npar = 1;
			if (t->par[t->npar - 1] < 100000) t->par[t->npar - 1] = t->par[t->npar - 1] * 10 + (c - '0');
		} else if (c == ';' || c == ':') {
			if (t->npar == 0) t->npar = 1;
			if (t->npar < (int)(sizeof t->par / sizeof *t->par)) t->par[t->npar++] = 0;
		} else if (c >= 0x3c && c <= 0x3f) {
			t->priv = c;
		} else if (c >= 0x20 && c <= 0x2f) {
			t->inter = c;
		} else if (c >= 0x40 && c <= 0x7e) {
			t->state = S_GROUND;
			csi(t, c);
		} else {
			t->state = S_GROUND;
		}
		break;
	}
}

void term_write(Term *t, const char *buf, size_t len)
{
	const unsigned char *s = (const unsigned char *)buf;
	int oldcy = t->cy;
	if (t->sel) { t->sel = 0; term_dirty_all(t); }
	for (size_t i = 0; i < len; i++) {
		unsigned char b = s[i];
		if (t->uneed) {
			if ((b & 0xc0) == 0x80) {
				t->ucp = t->ucp << 6 | (b & 0x3f);
				if (--t->uneed == 0)
					handle(t, t->ucp > 0x10ffff || (t->ucp >= 0xd800 && t->ucp <= 0xdfff) ? 0xfffd : t->ucp);
				continue;
			}
			t->uneed = 0;
			handle(t, 0xfffd);
		}
		if (b < 0x80) handle(t, b);
		else if ((b & 0xe0) == 0xc0) { t->ucp = b & 0x1f; t->uneed = 1; }
		else if ((b & 0xf0) == 0xe0) { t->ucp = b & 0x0f; t->uneed = 2; }
		else if ((b & 0xf8) == 0xf0) { t->ucp = b & 0x07; t->uneed = 3; }
		else handle(t, 0xfffd);
	}
	if (oldcy < t->rows) t->dirty[oldcy] = 1;
	t->dirty[t->cy] = 1;
}

/* ---------- rendering helpers ---------- */

const Cell *term_line(Term *t, int y, int *n)
{
	int idx = t->sb_len - t->scroll + y;
	if (idx < t->sb_len) {
		SBLine *l = &t->sb[(t->sb_head + idx) % t->sb_cap];
		*n = l->n;
		return l->c;
	}
	*n = t->cols;
	return t->line[idx - t->sb_len];
}

uint32_t term_rgb(Term *t, uint32_t c)
{
	if (c & COL_RGB) return c & 0xffffff;
	if (c < 256) return t->pal[c];
	return c == COL_DEFFG ? t->deffg : t->defbg;
}

int term_cursor_visible(Term *t) { return !t->hidecursor && t->scroll == 0; }

void term_scroll_view(Term *t, int n)
{
	if (t->alt) return;
	int s = CLAMP(t->scroll + n, 0, t->sb_len);
	if (s != t->scroll) { t->scroll = s; term_dirty_all(t); }
}

/* ---------- selection ---------- */

static int absy(Term *t, int y) { return t->sb_len - t->scroll + y; }

static const Cell *abs_line(Term *t, int ay, int *n)
{
	if (ay < t->sb_len) {
		SBLine *l = &t->sb[(t->sb_head + ay) % t->sb_cap];
		*n = l->n;
		return l->c;
	}
	*n = t->cols;
	return t->line[ay - t->sb_len];
}

static void sel_norm(Term *t, int *x1, int *y1, int *x2, int *y2)
{
	if (t->sy < t->ey || (t->sy == t->ey && t->sx <= t->ex)) {
		*x1 = t->sx; *y1 = t->sy; *x2 = t->ex; *y2 = t->ey;
	} else {
		*x1 = t->ex; *y1 = t->ey; *x2 = t->sx; *y2 = t->sy;
	}
}

int term_selected(Term *t, int x, int y)
{
	if (!t->sel) return 0;
	int x1, y1, x2, y2, ay = absy(t, y);
	sel_norm(t, &x1, &y1, &x2, &y2);
	if (ay < y1 || ay > y2) return 0;
	if (ay == y1 && x < x1) return 0;
	if (ay == y2 && x > x2) return 0;
	return 1;
}

void term_sel_start(Term *t, int x, int y)
{
	t->sel = 1;
	t->sx = t->ex = CLAMP(x, 0, t->cols - 1);
	t->sy = t->ey = absy(t, CLAMP(y, 0, t->rows - 1));
	term_dirty_all(t);
}

void term_sel_extend(Term *t, int x, int y)
{
	if (!t->sel) return;
	t->ex = CLAMP(x, 0, t->cols - 1);
	t->ey = absy(t, CLAMP(y, 0, t->rows - 1));
	term_dirty_all(t);
}

static int isword(uint32_t c) { return c > ' ' && !strchr("\"'`()[]{}<>|;,", (int)(c < 128 ? c : 'a')); }

void term_sel_word(Term *t, int x, int y)
{
	int n, ay = absy(t, CLAMP(y, 0, t->rows - 1));
	const Cell *l = abs_line(t, ay, &n);
	x = CLAMP(x, 0, t->cols - 1);
	int a = x, b = x;
	if (x < n && isword(l[x].cp ? l[x].cp : 'a')) {
		while (a > 0 && a - 1 < n && isword(l[a - 1].cp ? l[a - 1].cp : 'a')) a--;
		while (b + 1 < n && isword(l[b + 1].cp ? l[b + 1].cp : 'a')) b++;
	}
	t->sel = 1; t->sx = a; t->ex = b; t->sy = t->ey = ay;
	term_dirty_all(t);
}

void term_sel_line(Term *t, int y)
{
	t->sel = 1; t->sx = 0; t->ex = t->cols - 1;
	t->sy = t->ey = absy(t, CLAMP(y, 0, t->rows - 1));
	term_dirty_all(t);
}

void term_sel_clear(Term *t) { if (t->sel) { t->sel = 0; term_dirty_all(t); } }

char *term_sel_text(Term *t)
{
	if (!t->sel) return NULL;
	int x1, y1, x2, y2;
	sel_norm(t, &x1, &y1, &x2, &y2);
	size_t cap = (size_t)(y2 - y1 + 1) * (t->cols * 4 + 2) + 1, len = 0;
	char *s = xmalloc(cap);
	for (int y = y1; y <= y2; y++) {
		int n;
		const Cell *l = abs_line(t, y, &n);
		int a = y == y1 ? x1 : 0, b = y == y2 ? x2 : t->cols - 1;
		int end = MIN(b + 1, n);
		while (end > a && (l[end - 1].cp == ' ' || l[end - 1].cp == 0)) end--;
		for (int x = a; x < end; x++) {
			if (l[x].attr & A_WDUMMY) continue;
			len += utf8_encode(l[x].cp ? l[x].cp : ' ', s + len);
		}
		if (y < y2) s[len++] = '\n';
	}
	s[len] = 0;
	return s;
}

/* ---------- input encoding ---------- */

void term_key(Term *t, int key, int mods)
{
	static const char cur[] = "ABCDHF"; /* up down right left home end */
	static const int tilde[] = { 5, 6, 2, 3 };  /* pgup pgdn ins del */
	static const int fn[] = { 15, 17, 18, 19, 20, 21, 23, 24 };
	char buf[32];
	int m = mods ? mods + 1 : 0;

	if (t->scroll) { t->scroll = 0; term_dirty_all(t); }
	if (key >= TK_UP && key <= TK_END) {
		char c = cur[key - TK_UP];
		if (m) snprintf(buf, sizeof buf, "\033[1;%d%c", m, c);
		else snprintf(buf, sizeof buf, "\033%c%c", t->appcursor ? 'O' : '[', c);
	} else if (key >= TK_PGUP && key <= TK_DEL) {
		int n = tilde[key - TK_PGUP];
		if (m) snprintf(buf, sizeof buf, "\033[%d;%d~", n, m);
		else snprintf(buf, sizeof buf, "\033[%d~", n);
	} else if (key >= TK_F1 && key <= TK_F4) {
		char c = 'P' + (key - TK_F1);
		if (m) snprintf(buf, sizeof buf, "\033[1;%d%c", m, c);
		else snprintf(buf, sizeof buf, "\033O%c", c);
	} else if (key >= TK_F5 && key <= TK_F12) {
		int n = fn[key - TK_F5];
		if (m) snprintf(buf, sizeof buf, "\033[%d;%d~", n, m);
		else snprintf(buf, sizeof buf, "\033[%d~", n);
	} else {
		return;
	}
	outs(t, buf);
}

void term_paste(Term *t, const char *s, size_t len)
{
	if (t->scroll) { t->scroll = 0; term_dirty_all(t); }
	if (t->bracketpaste) outs(t, "\033[200~");
	size_t start = 0;
	for (size_t i = 0; i < len; i++) {
		if (s[i] == '\n' || s[i] == '\033') {
			out(t, s + start, i - start);
			if (s[i] == '\n' && !(i > 0 && s[i - 1] == '\r')) out(t, "\r", 1);
			start = i + 1;
		}
	}
	out(t, s + start, len - start);
	if (t->bracketpaste) outs(t, "\033[201~");
}

/* button: 0 left, 1 middle, 2 right, 3 none(motion), 64/65 wheel up/down */
int term_mouse(Term *t, int ev, int button, int x, int y, int mods)
{
	char buf[48];
	if (!t->mouse || (mods & TM_SHIFT)) return 0;
	if (ev == ME_MOTION) {
		if (t->mouse == 1000) return 1;
		if (t->mouse == 1002 && button == 3) return 1;
	}
	int b = button;
	if (ev == ME_MOTION) b += 32;
	if (mods & TM_ALT) b += 8;
	if (mods & TM_CTRL) b += 16;
	x = CLAMP(x, 0, t->cols - 1) + 1;
	y = CLAMP(y, 0, t->rows - 1) + 1;
	if (t->mousesgr) {
		snprintf(buf, sizeof buf, "\033[<%d;%d;%d%c", b, x, y, ev == ME_RELEASE ? 'm' : 'M');
	} else {
		if (ev == ME_RELEASE) b = 3 + (b & ~3);
		if (x > 223 || y > 223) return 1;
		snprintf(buf, sizeof buf, "\033[M%c%c%c", 32 + b, 32 + x, 32 + y);
	}
	outs(t, buf);
	return 1;
}

void term_focus(Term *t, int in)
{
	t->dirty[t->cy] = 1;
	if (t->focusrep) outs(t, in ? "\033[I" : "\033[O");
}

/* final colors of a view cell (bold-bright, reverse, selection applied) */
static uint32_t blend(uint32_t a, uint32_t b)
{
	return (((a >> 16 & 255) + (b >> 16 & 255)) / 2) << 16 |
	       (((a >> 8 & 255) + (b >> 8 & 255)) / 2) << 8 | ((a & 255) + (b & 255)) / 2;
}

void term_set_selection_color(Term *t, uint32_t bg)
{
	t->selbg = bg;
	t->has_selbg = 1;
}

void term_cell_colors(Term *t, const Cell *c, int x, int y, uint32_t *fg, uint32_t *bg)
{
	uint32_t f = c->fg, b = c->bg;
	if ((c->attr & A_BOLD) && f < 8) f += 8;
	uint32_t rf = term_rgb(t, f), rb = term_rgb(t, b);
	if (c->attr & A_FAINT) rf = blend(rf, rb);
	int sel = term_selected(t, x, y);
	int rev = !!(c->attr & A_REVERSE) ^ t->reverse ^ (sel && !t->has_selbg);
	if (rev) { uint32_t tmp = rf; rf = rb; rb = tmp; }
	if (sel && t->has_selbg) rb = t->selbg;
	if (c->attr & A_INVISIBLE) rf = rb;
	*fg = rf; *bg = rb;
}
