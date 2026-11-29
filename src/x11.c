/* x11.c - X11 (Xlib + Xft) frontend for Linux / BSD / macOS(XQuartz) */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__) || defined(__NetBSD__) || defined(__OpenBSD__)
#include <util.h>
#elif defined(__FreeBSD__) || defined(__DragonFly__)
#include <libutil.h>
#else
#include <pty.h>
#endif
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>

#include "term.h"
#include "config.h"

#define MAXFB 64

static Display *dpy;
static int scr;
static Window win;
static Pixmap buf;
static GC gc;
static Visual *vis;
static XftDraw *xd;
static XIM xim;
static XIC xic;
static Atom a_clip, a_utf8, a_targets, a_delete, a_netname, a_selprop, a_incr;

static FcPattern *pat[2];
static XftFont *fn[2];
static struct { XftFont *f; int bold; } fb[MAXFB];
static int nfb;
static uint32_t missing[64];
static int nmissing;

static int cw, ch, ascent, ww, wh, border;
static Term *T;
static int ptyfd = -1;
static pid_t child;
static char *primtext, *cliptext;
static int focused = 1, selecting, lastcx = -1, lastcy = -1;
static int rshift, gshift, bshift, rbits, gbits, bbits;

static void die(const char *msg)
{
	fprintf(stderr, "nterm: %s\n", msg);
	exit(1);
}

/* ---------- colors ---------- */

static void maskinfo(unsigned long m, int *shift, int *bits)
{
	*shift = 0; *bits = 0;
	if (!m) return;
	while (!(m & 1)) { m >>= 1; (*shift)++; }
	while (m & 1) { m >>= 1; (*bits)++; }
}

static unsigned long pix(uint32_t rgb)
{
	unsigned long r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
	return ((r >> (8 - rbits)) << rshift) | ((g >> (8 - gbits)) << gshift) | ((b >> (8 - bbits)) << bshift);
}

static XftColor xcol(uint32_t rgb)
{
	XftColor c;
	c.pixel = pix(rgb);
	c.color.red = (rgb >> 16 & 255) * 257;
	c.color.green = (rgb >> 8 & 255) * 257;
	c.color.blue = (rgb & 255) * 257;
	c.color.alpha = 0xffff;
	return c;
}

/* ---------- fonts ---------- */

static XftFont *openpat(FcPattern *base, uint32_t cp)
{
	FcPattern *p = FcPatternDuplicate(base), *m;
	FcResult r;
	if (cp) {
		FcCharSet *cs = FcCharSetCreate();
		FcCharSetAddChar(cs, cp);
		FcPatternAddCharSet(p, FC_CHARSET, cs);
		FcCharSetDestroy(cs);
		FcPatternAddBool(p, FC_SCALABLE, FcTrue);
	}
	FcConfigSubstitute(NULL, p, FcMatchPattern);
	XftDefaultSubstitute(dpy, scr, p);
	m = FcFontMatch(NULL, p, &r);
	FcPatternDestroy(p);
	if (!m) return NULL;
	XftFont *f = XftFontOpenPattern(dpy, m);
	if (!f) FcPatternDestroy(m);
	return f;
}

static void loadfonts(const char *name)
{
	pat[0] = FcNameParse((const FcChar8 *)name);
	if (!pat[0]) die("cannot parse font name");
	pat[1] = FcPatternDuplicate(pat[0]);
	FcPatternDel(pat[1], FC_WEIGHT);
	FcPatternAddInteger(pat[1], FC_WEIGHT, FC_WEIGHT_BOLD);
	fn[0] = openpat(pat[0], 0);
	if (!fn[0]) die("cannot open font");
	fn[1] = openpat(pat[1], 0);
	if (!fn[1]) fn[1] = fn[0];

	XGlyphInfo ext;
	XftTextExtentsUtf8(dpy, fn[0], (const FcChar8 *)"0", 1, &ext);
	cw = ext.xOff > 0 ? ext.xOff : fn[0]->max_advance_width;
	ascent = fn[0]->ascent;
	ch = fn[0]->ascent + fn[0]->descent;
}

static XftFont *glyph(uint32_t cp, int bold, FT_UInt *g)
{
	XftFont *f = fn[bold];
	if ((*g = XftCharIndex(dpy, f, cp))) return f;
	for (int i = 0; i < nfb; i++)
		if (fb[i].bold == bold && (*g = XftCharIndex(dpy, fb[i].f, cp))) return fb[i].f;
	for (int i = 0; i < nmissing && i < 64; i++)
		if (missing[i] == cp) return f;
	if (nfb < MAXFB) {
		XftFont *nf = openpat(pat[bold], cp);
		if (nf) {
			fb[nfb].f = nf; fb[nfb].bold = bold; nfb++;
			if ((*g = XftCharIndex(dpy, nf, cp))) return nf;
		}
	}
	missing[nmissing++ % 64] = cp;
	*g = 0;
	return f;
}

/* ---------- drawing ---------- */

static void drawrow(int y)
{
	static XftGlyphFontSpec *specs;
	static uint32_t *fgs, *bgs;
	static int cap;
	int n, cols = T->cols, py = border + y * ch;
	const Cell *l = term_line(T, y, &n);
	Cell blankc = { ' ', COL_DEFFG, COL_DEFBG, 0 };

	if (cap < cols) {
		cap = cols;
		specs = realloc(specs, cap * sizeof *specs);
		fgs = realloc(fgs, cap * sizeof *fgs);
		bgs = realloc(bgs, cap * sizeof *bgs);
		if (!specs || !fgs || !bgs) die("out of memory");
	}
	for (int x = 0; x < cols; x++)
		term_cell_colors(T, x < n ? &l[x] : &blankc, x, y, &fgs[x], &bgs[x]);

	/* background runs */
	for (int x = 0; x < cols;) {
		int e = x + 1;
		while (e < cols && bgs[e] == bgs[x]) e++;
		XSetForeground(dpy, gc, pix(bgs[x]));
		XFillRectangle(dpy, buf, gc, border + x * cw, py, (e - x) * cw, ch);
		x = e;
	}
	/* glyphs, batched by foreground color */
	int ns = 0;
	uint32_t runfg = 0;
	for (int x = 0; x < cols; x++) {
		const Cell *c = x < n ? &l[x] : &blankc;
		if (c->attr & (A_WDUMMY | A_INVISIBLE) || c->cp == ' ' || c->cp == 0) continue;
		if (ns && fgs[x] != runfg) {
			XftColor xc = xcol(runfg);
			XftDrawGlyphFontSpec(xd, &xc, specs, ns);
			ns = 0;
		}
		runfg = fgs[x];
		FT_UInt g;
		XftFont *f = glyph(c->cp, !!(c->attr & A_BOLD), &g);
		specs[ns].font = f;
		specs[ns].glyph = g;
		specs[ns].x = border + x * cw;
		if (c->attr & A_WIDE) { /* center narrow fallback glyphs in their two cells */
			XGlyphInfo gi;
			XftGlyphExtents(dpy, f, &g, 1, &gi);
			if (gi.xOff < 2 * cw) specs[ns].x += (2 * cw - gi.xOff) / 2;
		}
		specs[ns].y = py + ascent;
		ns++;
	}
	if (ns) {
		XftColor xc = xcol(runfg);
		XftDrawGlyphFontSpec(xd, &xc, specs, ns);
	}
	/* decorations */
	for (int x = 0; x < n && x < cols; x++) {
		if (!(l[x].attr & (A_UNDERLINE | A_STRUCK))) continue;
		XSetForeground(dpy, gc, pix(fgs[x]));
		int w = l[x].attr & A_WIDE ? 2 * cw : cw;
		if (l[x].attr & A_UNDERLINE) XFillRectangle(dpy, buf, gc, border + x * cw, py + ascent + 1, w, 1);
		if (l[x].attr & A_STRUCK) XFillRectangle(dpy, buf, gc, border + x * cw, py + ascent * 2 / 3, w, 1);
	}
}

static void drawcursor(void)
{
	if (!term_cursor_visible(T)) return;
	int x = T->cx, y = T->cy, px = border + x * cw, py = border + y * ch;
	const Cell *c = &T->line[y][x];
	int w = c->attr & A_WIDE ? 2 * cw : cw;
	XSetForeground(dpy, gc, pix(T->curcol));
	if (!focused) {
		XDrawRectangle(dpy, buf, gc, px, py, w - 1, ch - 1);
	} else if (T->cursorshape == CUR_BAR) {
		XFillRectangle(dpy, buf, gc, px, py, 2, ch);
	} else if (T->cursorshape == CUR_UNDERLINE) {
		XFillRectangle(dpy, buf, gc, px, py + ch - 2, w, 2);
	} else {
		XFillRectangle(dpy, buf, gc, px, py, w, ch);
		if (c->cp != ' ' && c->cp && !(c->attr & A_WDUMMY)) {
			FT_UInt g;
			XftFont *f = glyph(c->cp, !!(c->attr & A_BOLD), &g);
			XftColor xc = xcol(term_rgb(T, COL_DEFBG));
			XftGlyphFontSpec s = { f, g, px, py + ascent };
			XftDrawGlyphFontSpec(xd, &xc, &s, 1);
		}
	}
}

static void settitle(const char *s)
{
	XStoreName(dpy, win, s);
	XChangeProperty(dpy, win, a_netname, a_utf8, 8, PropModeReplace,
	                (const unsigned char *)s, strlen(s));
}

static void draw(void)
{
	if (lastcy >= 0 && lastcy < T->rows) T->dirty[lastcy] = 1;
	T->dirty[T->cy] = 1;
	for (int y = 0; y < T->rows; y++) {
		if (!T->dirty[y]) continue;
		drawrow(y);
		T->dirty[y] = 0;
	}
	drawcursor();
	XCopyArea(dpy, buf, win, gc, 0, 0, ww, wh, 0, 0);
	if (xic && (T->cx != lastcx || T->cy != lastcy)) {
		XPoint spot = { border + T->cx * cw, border + T->cy * ch + ascent };
		XVaNestedList l = XVaCreateNestedList(0, XNSpotLocation, &spot, NULL);
		XSetICValues(xic, XNPreeditAttributes, l, NULL);
		XFree(l);
	}
	lastcx = T->cx; lastcy = T->cy;
	if (T->title_changed) { settitle(T->title); T->title_changed = 0; }
	XFlush(dpy);
}

static void clearbuf(void)
{
	XSetForeground(dpy, gc, pix(term_rgb(T, COL_DEFBG)));
	XFillRectangle(dpy, buf, gc, 0, 0, ww, wh);
}

/* ---------- pty ---------- */

static void ttywrite(void *ud, const char *s, size_t n)
{
	(void)ud;
	while (n > 0) {
		ssize_t r = write(ptyfd, s, n);
		if (r < 0) { if (errno == EINTR || errno == EAGAIN) continue; return; }
		s += r; n -= r;
	}
}

static void sendstr(const char *s, size_t n)
{
	if (T->scroll) { T->scroll = 0; term_dirty_all(T); }
	ttywrite(NULL, s, n);
}

static void spawn(char **argv)
{
	struct winsize ws = { T->rows, T->cols, ww, wh };
	child = forkpty(&ptyfd, NULL, NULL, &ws);
	if (child < 0) die("forkpty failed");
	if (child == 0) {
		const char *sh = getenv("SHELL");
		if (!sh || !*sh) { struct passwd *pw = getpwuid(getuid()); sh = pw && pw->pw_shell ? pw->pw_shell : "/bin/sh"; }
		setenv("TERM", "xterm-256color", 1);
		setenv("COLORTERM", "truecolor", 1);
		unsetenv("COLUMNS"); unsetenv("LINES");
		signal(SIGCHLD, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGQUIT, SIG_DFL);
		signal(SIGTERM, SIG_DFL); signal(SIGALRM, SIG_DFL); signal(SIGPIPE, SIG_DFL);
		if (argv && argv[0]) execvp(argv[0], argv);
		else execlp(sh, sh, (char *)NULL);
		perror("nterm: exec");
		_exit(127);
	}
}

/* ---------- selection / clipboard ---------- */

static void own(Atom sel, Time t)
{
	char *s = term_sel_text(T);
	if (!s) return;
	if (sel == a_clip) { free(cliptext); cliptext = s; }
	else { free(primtext); primtext = s; }
	XSetSelectionOwner(dpy, sel, win, t);
}

static void selrequest(XSelectionRequestEvent *r)
{
	XSelectionEvent ev = { 0 };
	Atom prop = r->property != None ? r->property : r->target;
	char *txt = r->selection == a_clip ? cliptext : primtext;
	ev.type = SelectionNotify;
	ev.requestor = r->requestor;
	ev.selection = r->selection;
	ev.target = r->target;
	ev.time = r->time;
	ev.property = None;
	if (r->target == a_targets) {
		Atom t[3] = { a_targets, a_utf8, XA_STRING };
		XChangeProperty(dpy, r->requestor, prop, XA_ATOM, 32, PropModeReplace, (unsigned char *)t, 3);
		ev.property = prop;
	} else if ((r->target == a_utf8 || r->target == XA_STRING) && txt) {
		XChangeProperty(dpy, r->requestor, prop, r->target, 8, PropModeReplace,
		                (unsigned char *)txt, strlen(txt));
		ev.property = prop;
	}
	XSendEvent(dpy, r->requestor, False, 0, (XEvent *)&ev);
}

static void selnotify(XSelectionEvent *e)
{
	Atom type;
	int fmt;
	unsigned long nitems, after;
	unsigned char *data = NULL;
	if (e->property == None) {
		if (e->target == a_utf8) XConvertSelection(dpy, e->selection, XA_STRING, a_selprop, win, CurrentTime);
		return;
	}
	if (XGetWindowProperty(dpy, win, e->property, 0, 1 << 22, True, AnyPropertyType,
	                       &type, &fmt, &nitems, &after, &data) != Success)
		return;
	if (type != a_incr && fmt == 8 && data) term_paste(T, (char *)data, nitems);
	if (data) XFree(data);
}

static void paste(Atom sel) { XConvertSelection(dpy, sel, a_utf8, a_selprop, win, CurrentTime); }

/* ---------- input ---------- */

static int xmods(unsigned s)
{
	return (s & ShiftMask ? TM_SHIFT : 0) | (s & Mod1Mask ? TM_ALT : 0) | (s & ControlMask ? TM_CTRL : 0);
}

static void keypress(XKeyEvent *e)
{
	char b[64];
	KeySym ks = NoSymbol;
	Status st;
	int len, mods = xmods(e->state);

	if (xic) len = Xutf8LookupString(xic, e, b, sizeof b - 1, &ks, &st);
	else len = XLookupString(e, b, sizeof b - 1, &ks, NULL);
	if (len < 0) len = 0;

	if ((mods & (TM_CTRL | TM_SHIFT)) == (TM_CTRL | TM_SHIFT)) {
		if (ks == XK_C || ks == XK_c) { own(a_clip, e->time); return; }
		if (ks == XK_V || ks == XK_v) { paste(a_clip); return; }
	}
	if (mods == TM_SHIFT) {
		switch (ks) {
		case XK_Prior: term_scroll_view(T, T->rows - 1); return;
		case XK_Next: term_scroll_view(T, -(T->rows - 1)); return;
		case XK_Insert: paste(XA_PRIMARY); return;
		}
	}
	int k = 0;
	switch (ks) {
	case XK_Up: case XK_KP_Up: k = TK_UP; break;
	case XK_Down: case XK_KP_Down: k = TK_DOWN; break;
	case XK_Right: case XK_KP_Right: k = TK_RIGHT; break;
	case XK_Left: case XK_KP_Left: k = TK_LEFT; break;
	case XK_Home: case XK_KP_Home: k = TK_HOME; break;
	case XK_End: case XK_KP_End: k = TK_END; break;
	case XK_Prior: case XK_KP_Prior: k = TK_PGUP; break;
	case XK_Next: case XK_KP_Next: k = TK_PGDN; break;
	case XK_Insert: case XK_KP_Insert: k = TK_INS; break;
	case XK_Delete: case XK_KP_Delete: k = TK_DEL; break;
	default:
		if (ks >= XK_F1 && ks <= XK_F12) k = TK_F1 + (int)(ks - XK_F1);
	}
	if (k) { term_key(T, k, mods); return; }

	if (ks == XK_BackSpace) {
		char s[2] = { '\033', mods & TM_CTRL ? '\b' : 0x7f };
		if (mods & TM_ALT) sendstr(s, 2); else sendstr(s + 1, 1);
		return;
	}
	if (ks == XK_ISO_Left_Tab) { sendstr("\033[Z", 3); return; }
	if (ks == XK_KP_Enter) { sendstr("\r", 1); return; }
	if (len == 0) return;
	if (len == 1 && (mods & TM_ALT)) sendstr("\033", 1);
	sendstr(b, len);
}

static Time lastclick;
static int nclicks;

static void mousebtn(XButtonEvent *e, int press)
{
	int x = (e->x - border) / cw, y = (e->y - border) / ch, mods = xmods(e->state);
	if (e->x < border) x = 0;
	if (e->y < border) y = 0;
	int b = e->button == Button1 ? 0 : e->button == Button2 ? 1 : e->button == Button3 ? 2 :
	        e->button == Button4 ? 64 : e->button == Button5 ? 65 : -1;
	if (b < 0) return;

	if (b >= 64) {
		if (!press) return;
		if (term_mouse(T, ME_PRESS, b, x, y, mods)) return;
		if (T->alt) { for (int i = 0; i < 3; i++) term_key(T, b == 64 ? TK_UP : TK_DOWN, 0); }
		else term_scroll_view(T, b == 64 ? 3 : -3);
		return;
	}
	if (term_mouse(T, press ? ME_PRESS : ME_RELEASE, b, x, y, mods)) return;
	if (b == 0 && press) {
		nclicks = (e->time - lastclick < 300) ? nclicks % 3 + 1 : 1;
		lastclick = e->time;
		if (nclicks == 1) term_sel_start(T, x, y);
		else if (nclicks == 2) term_sel_word(T, x, y);
		else term_sel_line(T, y);
		selecting = 1;
	} else if (b == 0 && !press && selecting) {
		selecting = 0;
		if (nclicks == 1 && T->sx == T->ex && T->sy == T->ey) term_sel_clear(T);
		else own(XA_PRIMARY, e->time);
	} else if (b == 1 && press) {
		paste(XA_PRIMARY);
	}
}

static void motion(XMotionEvent *e)
{
	int x = (e->x - border) / cw, y = (e->y - border) / ch;
	if (e->x < border) x = 0;
	if (e->y < border) y = 0;
	if (selecting) {
		if (nclicks == 1) term_sel_extend(T, x, y);
		return;
	}
	int b = e->state & Button1Mask ? 0 : e->state & Button2Mask ? 1 : e->state & Button3Mask ? 2 : 3;
	term_mouse(T, ME_MOTION, b, x, y, xmods(e->state));
}

static void resize(int w, int h)
{
	if (w == ww && h == wh) return;
	ww = w; wh = h;
	XFreePixmap(dpy, buf);
	buf = XCreatePixmap(dpy, win, ww, wh, DefaultDepth(dpy, scr));
	XftDrawChange(xd, buf);
	clearbuf();
	int cols = (ww - 2 * border) / cw, rows = (wh - 2 * border) / ch;
	term_resize(T, cols < 2 ? 2 : cols, rows < 1 ? 1 : rows);
	term_dirty_all(T);
	struct winsize ws = { T->rows, T->cols, ww, wh };
	ioctl(ptyfd, TIOCSWINSZ, &ws);
}

static void ximinit(void)
{
	XIMStyles *styles = NULL;
	XIMStyle style = 0;
	if (!(xim = XOpenIM(dpy, NULL, NULL, NULL))) {
		XSetLocaleModifiers("@im=local");
		if (!(xim = XOpenIM(dpy, NULL, NULL, NULL))) {
			XSetLocaleModifiers("@im=");
			if (!(xim = XOpenIM(dpy, NULL, NULL, NULL))) return;
		}
	}
	if (!XGetIMValues(xim, XNQueryInputStyle, &styles, NULL) && styles) {
		for (int i = 0; i < styles->count_styles; i++)
			if (styles->supported_styles[i] == (XIMPreeditPosition | XIMStatusNothing))
				style = XIMPreeditPosition | XIMStatusNothing;
		XFree(styles);
	}
	if (style) {
		XPoint spot = { 0, 0 };
		XVaNestedList l = XVaCreateNestedList(0, XNSpotLocation, &spot, NULL);
		xic = XCreateIC(xim, XNInputStyle, style, XNClientWindow, win, XNFocusWindow, win,
		                XNPreeditAttributes, l, NULL);
		XFree(l);
	}
	if (!xic)
		xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
		                XNClientWindow, win, XNFocusWindow, win, NULL);
}

static void handle_event(XEvent *ev)
{
	switch (ev->type) {
	case KeyPress: keypress(&ev->xkey); break;
	case ButtonPress: mousebtn(&ev->xbutton, 1); break;
	case ButtonRelease: mousebtn(&ev->xbutton, 0); break;
	case MotionNotify: motion(&ev->xmotion); break;
	case ConfigureNotify: resize(ev->xconfigure.width, ev->xconfigure.height); break;
	case Expose: XCopyArea(dpy, buf, win, gc, 0, 0, ww, wh, 0, 0); break;
	case FocusIn:
		focused = 1; if (xic) XSetICFocus(xic); term_focus(T, 1); break;
	case FocusOut:
		focused = 0; if (xic) XUnsetICFocus(xic); term_focus(T, 0); break;
	case SelectionRequest: selrequest(&ev->xselectionrequest); break;
	case SelectionNotify: selnotify(&ev->xselection); break;
	case SelectionClear:
		if (ev->xselectionclear.selection == XA_PRIMARY) term_sel_clear(T);
		break;
	case ClientMessage:
		if ((Atom)ev->xclient.data.l[0] == a_delete) {
			kill(child, SIGHUP);
			exit(0);
		}
		break;
	}
}

static long long now_us(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return (long long)tv.tv_sec * 1000000 + tv.tv_usec;
}

static void usage(void)
{
	fputs("usage: nterm [-f font] [-g COLSxROWS] [-t title] [-e command [args...]]\n", stderr);
	exit(1);
}

int main(int argc, char **argv)
{
	const char *font = cfg_font, *title = "nterm";
	int cols = cfg_cols, rows = cfg_rows;
	char **cmd = NULL;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-e")) { if (i + 1 < argc) cmd = &argv[i + 1]; break; }
		else if (!strcmp(argv[i], "-f") && i + 1 < argc) font = argv[++i];
		else if (!strcmp(argv[i], "-t") && i + 1 < argc) title = argv[++i];
		else if (!strcmp(argv[i], "-g") && i + 1 < argc) {
			if (sscanf(argv[++i], "%dx%d", &cols, &rows) != 2) usage();
		} else usage();
	}

	setlocale(LC_CTYPE, "");
	XSetLocaleModifiers("");
	if (!(dpy = XOpenDisplay(NULL))) die("cannot open display");
	scr = DefaultScreen(dpy);
	vis = DefaultVisual(dpy, scr);
	if (vis->class != TrueColor) die("TrueColor visual required");
	maskinfo(vis->red_mask, &rshift, &rbits);
	maskinfo(vis->green_mask, &gshift, &gbits);
	maskinfo(vis->blue_mask, &bshift, &bbits);
	border = cfg_border;
	loadfonts(font);

	T = term_new(cols, rows, cfg_scrollback, ttywrite, NULL);
	if (!T) die("out of memory");
	term_set_colors(T, cfg_colors, cfg_fg, cfg_bg, cfg_cursor);

	ww = 2 * border + cols * cw;
	wh = 2 * border + rows * ch;
	XSetWindowAttributes wa = { 0 };
	wa.background_pixel = pix(cfg_bg);
	wa.bit_gravity = NorthWestGravity;
	wa.event_mask = KeyPressMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
	                StructureNotifyMask | ExposureMask | FocusChangeMask;
	win = XCreateWindow(dpy, RootWindow(dpy, scr), 0, 0, ww, wh, 0, DefaultDepth(dpy, scr),
	                    InputOutput, vis, CWBackPixel | CWBitGravity | CWEventMask, &wa);

	XSizeHints *sh = XAllocSizeHints();
	sh->flags = PResizeInc | PBaseSize | PMinSize;
	sh->width_inc = cw; sh->height_inc = ch;
	sh->base_width = sh->min_width = 2 * border;
	sh->base_height = sh->min_height = 2 * border;
	sh->min_width += 2 * cw; sh->min_height += ch;
	XClassHint ch_ = { "nterm", "Nterm" };
	XWMHints wmh = { .flags = InputHint, .input = True };
	XSetWMProperties(dpy, win, NULL, NULL, NULL, 0, sh, &wmh, &ch_);
	XFree(sh);

	a_clip = XInternAtom(dpy, "CLIPBOARD", False);
	a_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
	a_targets = XInternAtom(dpy, "TARGETS", False);
	a_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	a_netname = XInternAtom(dpy, "_NET_WM_NAME", False);
	a_selprop = XInternAtom(dpy, "NTERM_SEL", False);
	a_incr = XInternAtom(dpy, "INCR", False);
	XSetWMProtocols(dpy, win, &a_delete, 1);
	settitle(title);

	gc = XCreateGC(dpy, win, 0, NULL);
	XSetGraphicsExposures(dpy, gc, False);
	buf = XCreatePixmap(dpy, win, ww, wh, DefaultDepth(dpy, scr));
	xd = XftDrawCreate(dpy, buf, vis, DefaultColormap(dpy, scr));
	clearbuf();

	ximinit();
	if (xic) {
		long fev = 0;
		XGetICValues(xic, XNFilterEvents, &fev, NULL);
		XSelectInput(dpy, win, wa.event_mask | fev);
	}
	XMapWindow(dpy, win);
	signal(SIGPIPE, SIG_IGN);
	spawn(cmd);

	int xfd = ConnectionNumber(dpy);
	static char rbuf[65536];
	long long first = 0; /* time of the first undrawn change */
	for (;;) {
		fd_set rfd;
		FD_ZERO(&rfd);
		FD_SET(ptyfd, &rfd);
		FD_SET(xfd, &rfd);
		struct timeval tv = { 0, 0 }, *tvp = NULL;
		if (first) {
			long long left = first + 8000 - now_us();
			tv.tv_usec = left > 2000 ? 2000 : left > 0 ? left : 0;
			tvp = &tv;
		}
		if (XPending(dpy)) {
			FD_ZERO(&rfd);
		} else if (select((ptyfd > xfd ? ptyfd : xfd) + 1, &rfd, NULL, NULL, tvp) < 0) {
			if (errno == EINTR) continue;
			die("select failed");
		}
		int got = 0;
		if (FD_ISSET(ptyfd, &rfd)) {
			ssize_t n = read(ptyfd, rbuf, sizeof rbuf);
			if (n < 0 && (errno == EINTR || errno == EAGAIN)) n = 0;
			else if (n <= 0) exit(0);  /* child exited */
			if (n > 0) { term_write(T, rbuf, n); got = 1; }
		}
		while (XPending(dpy)) {
			XEvent ev;
			XNextEvent(dpy, &ev);
			if (XFilterEvent(&ev, None)) continue;
			handle_event(&ev);
			got = 1;
		}
		if (got && !first) first = now_us();
		/* draw when output pauses, or at least every 8ms while it keeps flowing */
		if (first && (!got || now_us() - first >= 8000)) {
			draw();
			first = 0;
		}
	}
}
