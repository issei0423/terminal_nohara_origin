/* term.h - platform independent terminal core */
#ifndef TERM_H
#define TERM_H

#include <stddef.h>
#include <stdint.h>

/* colors: 0..255 palette, COL_DEFFG/COL_DEFBG defaults, COL_RGB|0xRRGGBB truecolor */
#define COL_DEFFG 256u
#define COL_DEFBG 257u
#define COL_RGB   0x80000000u

enum {
	A_BOLD      = 1 << 0,
	A_FAINT     = 1 << 1,
	A_ITALIC    = 1 << 2,
	A_UNDERLINE = 1 << 3,
	A_REVERSE   = 1 << 4,
	A_INVISIBLE = 1 << 5,
	A_STRUCK    = 1 << 6,
	A_WIDE      = 1 << 7,  /* first half of a double width char */
	A_WDUMMY    = 1 << 8,  /* second half of a double width char */
};

typedef struct {
	uint32_t cp;
	uint32_t fg, bg;
	uint16_t attr;
} Cell;

typedef struct {
	Cell *c;
	int n;
} SBLine;

enum { CUR_BLOCK, CUR_UNDERLINE, CUR_BAR };

enum { /* keys for term_key() */
	TK_UP = 1, TK_DOWN, TK_RIGHT, TK_LEFT, TK_HOME, TK_END,
	TK_PGUP, TK_PGDN, TK_INS, TK_DEL,
	TK_F1, TK_F2, TK_F3, TK_F4, TK_F5, TK_F6,
	TK_F7, TK_F8, TK_F9, TK_F10, TK_F11, TK_F12,
};
enum { TM_SHIFT = 1, TM_ALT = 2, TM_CTRL = 4 };
enum { ME_PRESS, ME_RELEASE, ME_MOTION };

typedef struct Term Term;
typedef void (*TermWriteFn)(void *ud, const char *buf, size_t len);

struct Term {
	int cols, rows;
	Cell **line;            /* current screen (points into scr[alt]) */
	Cell **scr[2];          /* main / alternate */
	int alt;

	SBLine *sb;             /* scrollback ring */
	int sb_cap, sb_len, sb_head;
	int scroll;             /* view offset into scrollback (0 = bottom) */

	int cx, cy, wrapnext;
	Cell tmpl;              /* current attributes */
	struct { int cx, cy; Cell tmpl; int charset; } saved[2];
	int top, bot;
	uint8_t *tabs;
	uint8_t *dirty;         /* per view row */

	/* modes */
	int appcursor, appkeypad, hidecursor, bracketpaste, autowrap;
	int origin, insert, reverse, focusrep;
	int mouse;              /* 0, 1000, 1002, 1003 */
	int mousesgr;
	int cursorshape;
	int charset[2], gl;     /* G0/G1: 0 = ascii, 1 = dec line drawing */

	/* parser */
	int state;
	int par[32], npar;
	char priv, inter;
	char osc[512];
	int nosc;
	uint32_t ucp;
	int uneed;
	uint32_t lastc;

	/* selection (absolute line coordinates) */
	int sel, sx, sy, ex, ey;

	uint32_t pal[256];
	uint32_t deffg, defbg, curcol, selbg;
	int has_selbg;

	char title[256];
	int title_changed;
	char cwd[512];      /* the shell's folder as it reported it: OSC 7 (a file:// URI) or OSC 9;9 (a path) */
	int cwd_changed;

	TermWriteFn write;
	void *ud;
};

Term *term_new(int cols, int rows, int scrollback, TermWriteFn wr, void *ud);
void term_free(Term *t);
void term_set_colors(Term *t, const unsigned *c16, unsigned fg, unsigned bg, unsigned cursor);
void term_set_selection_color(Term *t, uint32_t bg);
void term_resize(Term *t, int cols, int rows);
void term_write(Term *t, const char *buf, size_t len);   /* output from the child */

/* rendering helpers */
const Cell *term_line(Term *t, int y, int *n);  /* view row -> cells */
uint32_t term_rgb(Term *t, uint32_t col);
int term_selected(Term *t, int x, int y);
int term_cursor_visible(Term *t);
void term_cell_colors(Term *t, const Cell *c, int x, int y, uint32_t *fg, uint32_t *bg);

/* view */
void term_scroll_view(Term *t, int n); /* +n = up (older) */
void term_dirty_all(Term *t);

/* selection (view coords) */
void term_sel_start(Term *t, int x, int y);
void term_sel_extend(Term *t, int x, int y);
void term_sel_word(Term *t, int x, int y);
void term_sel_line(Term *t, int y);
void term_sel_clear(Term *t);
char *term_sel_text(Term *t);   /* malloc'd UTF-8, NULL if empty */

/* input helpers: they write the encoded bytes to the child */
void term_key(Term *t, int key, int mods);
void term_paste(Term *t, const char *s, size_t len);
int  term_mouse(Term *t, int ev, int button, int x, int y, int mods); /* 1 if reported */
void term_focus(Term *t, int in);

int  utf8_encode(uint32_t cp, char *out);
int  term_wcwidth(uint32_t cp);

#endif
