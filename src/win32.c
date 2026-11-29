/* win32.c - Windows frontend: Win32 + GDI + ConPTY (Windows 10 1809 or later) */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <imm.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "term.h"
#include "config.h"

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif
#define WM_PTY       (WM_APP + 1)
#define WM_CHILDEXIT (WM_APP + 2)
#define TIMER_DRAW   1

typedef void *PCON;
typedef HRESULT (WINAPI *CreatePC_t)(COORD, HANDLE, HANDLE, DWORD, PCON *);
typedef HRESULT (WINAPI *ResizePC_t)(PCON, COORD);
typedef void (WINAPI *ClosePC_t)(PCON);
static CreatePC_t pCreatePC;
static ResizePC_t pResizePC;
static ClosePC_t pClosePC;

static HWND hwnd;
static HDC memdc;
static HBITMAP membmp;
static HFONT font[2];
static int cw, ch, ascent, ww, wh, border, dpi = 96;
static HANDLE reader_thread;
static Term *T;
static PCON pcon;
static HANDLE pin, pout, proc;
static CRITICAL_SECTION lock;
static char *rbuf;
static size_t rlen, rcap;
static int posted, timer_on, focused = 1, selecting, nclicks;
static DWORD lastclick;
static WCHAR hisur;
static WCHAR fontname[LF_FACESIZE];
static int fontsize;

static void fatal(const WCHAR *msg)
{
	MessageBoxW(NULL, msg, L"nterm", MB_ICONERROR);
	ExitProcess(1);
}

static COLORREF cref(uint32_t rgb) { return RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255); }

/* ---------- pty ---------- */

static void ttywrite(void *ud, const char *s, size_t n)
{
	(void)ud;
	while (n > 0) {
		DWORD w = 0;
		if (!WriteFile(pin, s, (DWORD)n, &w, NULL)) return;
		s += w; n -= w;
	}
}

static void sendstr(const char *s, size_t n)
{
	if (T->scroll) { T->scroll = 0; term_dirty_all(T); }
	ttywrite(NULL, s, n);
}

static DWORD WINAPI reader(LPVOID arg)
{
	static char b[65536];
	DWORD n;
	(void)arg;
	while (ReadFile(pout, b, sizeof b, &n, NULL) && n) {
		EnterCriticalSection(&lock);
		if (rlen + n > rcap) {
			rcap = (rlen + n) * 2;
			rbuf = realloc(rbuf, rcap);
		}
		memcpy(rbuf + rlen, b, n);
		rlen += n;
		int post = !posted;
		posted = 1;
		LeaveCriticalSection(&lock);
		if (post) PostMessageW(hwnd, WM_PTY, 0, 0);
	}
	return 0;
}

static DWORD WINAPI waiter(LPVOID arg)
{
	(void)arg;
	WaitForSingleObject(proc, INFINITE);
	PostMessageW(hwnd, WM_CHILDEXIT, 0, 0);
	return 0;
}

static void spawn(WCHAR *cmdline)
{
	HANDLE inR, inW, outR, outW;
	HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
	pCreatePC = (CreatePC_t)(void *)GetProcAddress(k32, "CreatePseudoConsole");
	pResizePC = (ResizePC_t)(void *)GetProcAddress(k32, "ResizePseudoConsole");
	pClosePC = (ClosePC_t)(void *)GetProcAddress(k32, "ClosePseudoConsole");
	if (!pCreatePC || !pResizePC || !pClosePC) fatal(L"ConPTY is not available (Windows 10 1809+ required).");

	if (!CreatePipe(&inR, &inW, NULL, 0) || !CreatePipe(&outR, &outW, NULL, 0)) fatal(L"CreatePipe failed");
	COORD sz = { (SHORT)T->cols, (SHORT)T->rows };
	if (FAILED(pCreatePC(sz, inR, outW, 0, &pcon))) fatal(L"CreatePseudoConsole failed");
	CloseHandle(inR);
	CloseHandle(outW);
	pin = inW; pout = outR;

	STARTUPINFOEXW si;
	PROCESS_INFORMATION pi;
	SIZE_T asz = 0;
	ZeroMemory(&si, sizeof si);
	si.StartupInfo.cb = sizeof si;
	InitializeProcThreadAttributeList(NULL, 1, 0, &asz);
	si.lpAttributeList = HeapAlloc(GetProcessHeap(), 0, asz);
	if (!si.lpAttributeList || !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &asz) ||
	    !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
	                               pcon, sizeof pcon, NULL, NULL))
		fatal(L"cannot set up process attributes");
	SetEnvironmentVariableW(L"TERM", L"xterm-256color");
	SetEnvironmentVariableW(L"COLORTERM", L"truecolor");
	if (!CreateProcessW(NULL, cmdline, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
	                    NULL, NULL, &si.StartupInfo, &pi)) {
		WCHAR msg[600];
		_snwprintf(msg, 600, L"cannot start: %ls", cmdline);
		msg[599] = 0;
		fatal(msg);
	}
	DeleteProcThreadAttributeList(si.lpAttributeList);
	HeapFree(GetProcessHeap(), 0, si.lpAttributeList);
	CloseHandle(pi.hThread);
	proc = pi.hProcess;
	reader_thread = CreateThread(NULL, 0, reader, NULL, 0, NULL);
	CloseHandle(CreateThread(NULL, 0, waiter, NULL, 0, NULL));
}

/* ---------- drawing ---------- */

static void loadfonts(void)
{
	int h = -MulDiv(fontsize, dpi, 72);
	border = MulDiv(cfg_border, dpi, 96);
	for (int i = 0; i < 2; i++) {
		if (font[i]) DeleteObject(font[i]);
		font[i] = CreateFontW(h, 0, 0, 0, i ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
		                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
		                      FIXED_PITCH | FF_MODERN, fontname);
		if (!font[i]) fatal(L"cannot create font");
	}
	HDC tmp = CreateCompatibleDC(NULL);
	HGDIOBJ old = SelectObject(tmp, font[0]);
	TEXTMETRICW tm;
	SIZE s;
	GetTextMetricsW(tmp, &tm);
	GetTextExtentPoint32W(tmp, L"0", 1, &s);
	SelectObject(tmp, old);
	DeleteDC(tmp);
	cw = s.cx > 0 ? s.cx : tm.tmAveCharWidth;
	ch = tm.tmHeight;
	ascent = tm.tmAscent;
}

static void drawrow(int y)
{
	static uint32_t *fgs, *bgs;
	static WCHAR *wb;
	static INT *dx;
	static int cap;
	int n, cols = T->cols, py = border + y * ch;
	const Cell *l = term_line(T, y, &n);
	Cell blankc = { ' ', COL_DEFFG, COL_DEFBG, 0 };

	if (cap < cols) {
		cap = cols;
		fgs = realloc(fgs, cap * sizeof *fgs);
		bgs = realloc(bgs, cap * sizeof *bgs);
		wb = realloc(wb, cap * 2 * sizeof *wb);
		dx = realloc(dx, cap * 2 * sizeof *dx);
		if (!fgs || !bgs || !wb || !dx) fatal(L"out of memory");
	}
	for (int x = 0; x < cols; x++)
		term_cell_colors(T, x < n ? &l[x] : &blankc, x, y, &fgs[x], &bgs[x]);

	HBRUSH br = (HBRUSH)GetStockObject(DC_BRUSH);
	for (int x = 0; x < cols;) {
		int e = x + 1;
		while (e < cols && bgs[e] == bgs[x]) e++;
		RECT r = { border + x * cw, py, border + e * cw, py + ch };
		SetDCBrushColor(memdc, cref(bgs[x]));
		FillRect(memdc, &r, br);
		x = e;
	}

	/* text runs of equal color and weight */
	for (int x = 0; x < cols && x < n;) {
		const Cell *c = &l[x];
		if (c->attr & (A_WDUMMY | A_INVISIBLE) || c->cp == ' ' || c->cp == 0) { x++; continue; }
		int bold = !!(c->attr & A_BOLD), start = x, k = 0;
		uint32_t fg = fgs[x];
		while (x < cols && x < n) {
			const Cell *d = &l[x];
			if (d->attr & A_WDUMMY) { x++; continue; }
			if (fgs[x] != fg || !!(d->attr & A_BOLD) != bold) break;
			int adv = d->attr & A_WIDE ? 2 * cw : cw;
			uint32_t cp = (d->cp && !(d->attr & A_INVISIBLE)) ? d->cp : ' ';
			if (cp >= 0x10000) {
				cp -= 0x10000;
				wb[k] = 0xd800 + (cp >> 10); dx[k++] = adv;
				wb[k] = 0xdc00 + (cp & 0x3ff); dx[k++] = 0;
			} else {
				wb[k] = (WCHAR)cp; dx[k++] = adv;
			}
			x++;
		}
		SelectObject(memdc, font[bold]);
		SetTextColor(memdc, cref(fg));
		ExtTextOutW(memdc, border + start * cw, py, 0, NULL, wb, k, dx);
	}

	HBRUSH lb = (HBRUSH)GetStockObject(DC_BRUSH);
	for (int x = 0; x < n && x < cols; x++) {
		if (!(l[x].attr & (A_UNDERLINE | A_STRUCK))) continue;
		int w = l[x].attr & A_WIDE ? 2 * cw : cw;
		SetDCBrushColor(memdc, cref(fgs[x]));
		if (l[x].attr & A_UNDERLINE) {
			RECT r = { border + x * cw, py + ascent + 1, border + x * cw + w, py + ascent + 2 };
			FillRect(memdc, &r, lb);
		}
		if (l[x].attr & A_STRUCK) {
			RECT r = { border + x * cw, py + ascent * 2 / 3, border + x * cw + w, py + ascent * 2 / 3 + 1 };
			FillRect(memdc, &r, lb);
		}
	}
}

static int lastcx = -1, lastcy = -1;

static void drawcursor(void)
{
	if (!term_cursor_visible(T)) return;
	int x = T->cx, y = T->cy, px = border + x * cw, py = border + y * ch;
	const Cell *c = &T->line[y][x];
	int w = c->attr & A_WIDE ? 2 * cw : cw;
	HBRUSH br = (HBRUSH)GetStockObject(DC_BRUSH);
	SetDCBrushColor(memdc, cref(T->curcol));
	RECT r = { px, py, px + w, py + ch };
	if (!focused) {
		FrameRect(memdc, &r, br);
	} else if (T->cursorshape == CUR_BAR) {
		r.right = px + 2; FillRect(memdc, &r, br);
	} else if (T->cursorshape == CUR_UNDERLINE) {
		r.top = py + ch - 2; FillRect(memdc, &r, br);
	} else {
		FillRect(memdc, &r, br);
		if (c->cp != ' ' && c->cp && !(c->attr & A_WDUMMY)) {
			WCHAR s[2];
			int k = 1;
			uint32_t cp = c->cp;
			if (cp >= 0x10000) { cp -= 0x10000; s[0] = 0xd800 + (cp >> 10); s[1] = 0xdc00 + (cp & 0x3ff); k = 2; }
			else s[0] = (WCHAR)cp;
			SelectObject(memdc, font[!!(c->attr & A_BOLD)]);
			SetTextColor(memdc, cref(term_rgb(T, COL_DEFBG)));
			ExtTextOutW(memdc, px, py, 0, NULL, s, k, NULL);
		}
	}
}

static void render(void)
{
	if (!memdc) return;
	if (lastcy >= 0 && lastcy < T->rows) T->dirty[lastcy] = 1;
	T->dirty[T->cy] = 1;
	for (int y = 0; y < T->rows; y++) {
		if (!T->dirty[y]) continue;
		drawrow(y);
		T->dirty[y] = 0;
	}
	drawcursor();
	lastcx = T->cx; lastcy = T->cy;
	if (T->title_changed) {
		WCHAR wt[256];
		if (MultiByteToWideChar(CP_UTF8, 0, T->title, -1, wt, 256)) SetWindowTextW(hwnd, wt);
		T->title_changed = 0;
	}
	InvalidateRect(hwnd, NULL, FALSE);
}

static void schedule(void)
{
	if (!timer_on) { SetTimer(hwnd, TIMER_DRAW, 5, NULL); timer_on = 1; }
}

static void makebuffer(void)
{
	HDC dc = GetDC(hwnd);
	if (!memdc) {
		memdc = CreateCompatibleDC(dc);
		SetBkMode(memdc, TRANSPARENT);
	}
	HBITMAP nb = CreateCompatibleBitmap(dc, ww > 0 ? ww : 1, wh > 0 ? wh : 1);
	ReleaseDC(hwnd, dc);
	SelectObject(memdc, nb);
	if (membmp) DeleteObject(membmp);
	membmp = nb;
	RECT r = { 0, 0, ww, wh };
	SetDCBrushColor(memdc, cref(term_rgb(T, COL_DEFBG)));
	FillRect(memdc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}

/* recompute the grid from the window size (after a resize or a font change) */
static void relayout(void)
{
	makebuffer();
	int cols = (ww - 2 * border) / cw, rows = (wh - 2 * border) / ch;
	term_resize(T, cols < 2 ? 2 : cols, rows < 1 ? 1 : rows);
	term_dirty_all(T);
	if (pcon) {
		COORD sz = { (SHORT)T->cols, (SHORT)T->rows };
		pResizePC(pcon, sz);
	}
	render();
}

static void resize(int w, int h)
{
	if (w <= 0 || h <= 0 || (w == ww && h == wh)) return;
	ww = w; wh = h;
	relayout();
}

static void setfontsize(int pt)
{
	if (pt < 5 || pt > 72 || pt == fontsize) return;
	fontsize = pt;
	loadfonts();
	relayout();
}

/* NTERM_DUMP=path: write the final screen as UTF-8 text on exit (used by the CI smoke test) */
static void dumpscreen(void)
{
	WCHAR path[MAX_PATH];
	if (!GetEnvironmentVariableW(L"NTERM_DUMP", path, MAX_PATH)) return;
	FILE *f = _wfopen(path, L"wb");
	if (!f) return;
	for (int y = 0; y < T->rows; y++) {
		int n;
		const Cell *l = term_line(T, y, &n);
		while (n > 0 && (l[n - 1].cp == ' ' || l[n - 1].cp == 0)) n--;
		for (int x = 0; x < n; x++) {
			char b[4];
			if (l[x].attr & A_WDUMMY) continue;
			fwrite(b, 1, utf8_encode(l[x].cp ? l[x].cp : ' ', b), f);
		}
		fputc('\n', f);
	}
	fclose(f);
}

/* ---------- clipboard ---------- */

static void copy_sel(void)
{
	char *s = term_sel_text(T);
	if (!s) return;
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
	/* worst case every \n becomes \r\n */
	HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (size_t)n * 2 * sizeof(WCHAR));
	if (g) {
		WCHAR *w = GlobalLock(g), *tmp = malloc((size_t)n * sizeof(WCHAR));
		if (w && tmp) {
			MultiByteToWideChar(CP_UTF8, 0, s, -1, tmp, n);
			int j = 0;
			for (int i = 0; i < n; i++) {
				if (tmp[i] == L'\n') w[j++] = L'\r';
				w[j++] = tmp[i];
			}
		}
		free(tmp);
		GlobalUnlock(g);
		if (OpenClipboard(hwnd)) {
			EmptyClipboard();
			if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
			CloseClipboard();
		} else {
			GlobalFree(g);
		}
	}
	free(s);
}

static void paste_clip(void)
{
	if (!OpenClipboard(hwnd)) return;
	HANDLE h = GetClipboardData(CF_UNICODETEXT);
	WCHAR *w = h ? GlobalLock(h) : NULL;
	if (w) {
		int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
		char *s = malloc(n > 0 ? n : 1);
		if (s && n > 0) {
			WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
			term_paste(T, s, strlen(s));
		}
		free(s);
		GlobalUnlock(h);
	}
	CloseClipboard();
}

/* ---------- input ---------- */

static int kmods(void)
{
	return (GetKeyState(VK_SHIFT) < 0 ? TM_SHIFT : 0) | (GetKeyState(VK_MENU) < 0 ? TM_ALT : 0) |
	       (GetKeyState(VK_CONTROL) < 0 ? TM_CTRL : 0);
}

/* returns 1 when the key was consumed (no WM_CHAR translation wanted) */
static int keydown(WPARAM vk)
{
	int mods = kmods(), k = 0;
	if (vk == VK_F4 && mods == TM_ALT) return 0; /* let Alt+F4 close the window */
	if ((mods & (TM_CTRL | TM_SHIFT)) == (TM_CTRL | TM_SHIFT) && !(mods & TM_ALT)) {
		if (vk == 'C') { copy_sel(); return 1; }
		if (vk == 'V') { paste_clip(); return 1; }
	}
	if (mods == TM_SHIFT) {
		if (vk == VK_PRIOR) { term_scroll_view(T, T->rows - 1); schedule(); return 1; }
		if (vk == VK_NEXT) { term_scroll_view(T, -(T->rows - 1)); schedule(); return 1; }
		if (vk == VK_INSERT) { paste_clip(); return 1; }
	}
	switch (vk) {
	case VK_UP: k = TK_UP; break;
	case VK_DOWN: k = TK_DOWN; break;
	case VK_RIGHT: k = TK_RIGHT; break;
	case VK_LEFT: k = TK_LEFT; break;
	case VK_HOME: k = TK_HOME; break;
	case VK_END: k = TK_END; break;
	case VK_PRIOR: k = TK_PGUP; break;
	case VK_NEXT: k = TK_PGDN; break;
	case VK_INSERT: k = TK_INS; break;
	case VK_DELETE: k = TK_DEL; break;
	default:
		if (vk >= VK_F1 && vk <= VK_F12) k = TK_F1 + (int)(vk - VK_F1);
	}
	if (k) { term_key(T, k, mods); return 1; }
	if (vk == VK_BACK) {
		char s[2] = { '\033', mods & TM_CTRL ? '\b' : 0x7f };
		if (mods & TM_ALT) sendstr(s, 2); else sendstr(s + 1, 1);
		return 1;
	}
	if (vk == VK_TAB && (mods & TM_SHIFT)) { sendstr("\033[Z", 3); return 1; }
	if (vk == VK_SPACE && (mods & TM_CTRL)) { sendstr("", 1); return 1; }
	return 0;
}

static void charin(WCHAR c, int alt)
{
	char b[8];
	uint32_t cp = c;
	if (c >= 0xd800 && c <= 0xdbff) { hisur = c; return; }
	if (c >= 0xdc00 && c <= 0xdfff) {
		if (!hisur) return;
		cp = 0x10000 + ((uint32_t)(hisur - 0xd800) << 10) + (c - 0xdc00);
		hisur = 0;
	}
	int n = 0;
	if (alt) b[n++] = '\033';
	n += utf8_encode(cp, b + n);
	sendstr(b, n);
}

static void mouse(UINT msg, WPARAM wp, LPARAM lp)
{
	int px = (short)LOWORD(lp), py = (short)HIWORD(lp);
	int x = px < border ? 0 : (px - border) / cw, y = py < border ? 0 : (py - border) / ch;
	int mods = (wp & MK_SHIFT ? TM_SHIFT : 0) | (wp & MK_CONTROL ? TM_CTRL : 0) |
	           (GetKeyState(VK_MENU) < 0 ? TM_ALT : 0);
	int b = -1, press = 0;

	switch (msg) {
	case WM_LBUTTONDOWN: b = 0; press = 1; break;
	case WM_LBUTTONUP:   b = 0; break;
	case WM_MBUTTONDOWN: b = 1; press = 1; break;
	case WM_MBUTTONUP:   b = 1; break;
	case WM_RBUTTONDOWN: b = 2; press = 1; break;
	case WM_RBUTTONUP:   b = 2; break;
	case WM_MOUSEMOVE:
		if (selecting) { if (nclicks == 1) { term_sel_extend(T, x, y); schedule(); } return; }
		b = wp & MK_LBUTTON ? 0 : wp & MK_MBUTTON ? 1 : wp & MK_RBUTTON ? 2 : 3;
		term_mouse(T, ME_MOTION, b, x, y, mods);
		return;
	}
	if (press) SetCapture(hwnd); else ReleaseCapture();
	if (term_mouse(T, press ? ME_PRESS : ME_RELEASE, b, x, y, mods)) return;

	if (b == 0 && press) {
		DWORD t = GetMessageTime();
		nclicks = (t - lastclick < GetDoubleClickTime()) ? nclicks % 3 + 1 : 1;
		lastclick = t;
		if (nclicks == 1) term_sel_start(T, x, y);
		else if (nclicks == 2) term_sel_word(T, x, y);
		else term_sel_line(T, y);
		selecting = 1;
	} else if (b == 0 && !press && selecting) {
		selecting = 0;
		if (nclicks == 1 && T->sx == T->ex && T->sy == T->ey) term_sel_clear(T);
		else copy_sel(); /* copy on select, like PuTTY */
	} else if ((b == 1 || b == 2) && press) {
		paste_clip();
	}
	schedule();
}

static void ime_position(void)
{
	HIMC imc = ImmGetContext(hwnd);
	if (!imc) return;
	COMPOSITIONFORM cf;
	cf.dwStyle = CFS_POINT;
	cf.ptCurrentPos.x = border + T->cx * cw;
	cf.ptCurrentPos.y = border + T->cy * ch;
	ImmSetCompositionWindow(imc, &cf);
	LOGFONTW lf;
	if (GetObjectW(font[0], sizeof lf, &lf)) ImmSetCompositionFontW(imc, &lf);
	ImmReleaseContext(hwnd, imc);
}

static void drain(void)
{
	char *data;
	size_t n;
	EnterCriticalSection(&lock);
	data = rbuf; n = rlen;
	rbuf = NULL; rlen = rcap = 0; posted = 0;
	LeaveCriticalSection(&lock);
	if (n) term_write(T, data, n);
	free(data);
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_PTY:
		drain();
		schedule();
		return 0;
	case WM_TIMER:
		if (wp == TIMER_DRAW) { KillTimer(h, TIMER_DRAW); timer_on = 0; render(); }
		return 0;
	case WM_CHILDEXIT:
		/* closing the pseudo console flushes its last output; let the reader drain it */
		if (pcon) { pClosePC(pcon); pcon = NULL; }
		if (reader_thread) WaitForSingleObject(reader_thread, 3000);
		drain();
		dumpscreen();
		DestroyWindow(h);
		return 0;
	case 0x02E0: { /* WM_DPICHANGED */
		RECT *r = (RECT *)lp;
		dpi = HIWORD(wp);
		loadfonts();
		ww = wh = -1; /* force relayout from the WM_SIZE that follows */
		SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
		             SWP_NOZORDER | SWP_NOACTIVATE);
		RECT cr;
		GetClientRect(h, &cr);
		resize(cr.right, cr.bottom);
		return 0;
	}
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(h, &ps);
		BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left,
		       ps.rcPaint.bottom - ps.rcPaint.top, memdc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
		EndPaint(h, &ps);
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_SIZE:
		if (wp != SIZE_MINIMIZED) resize(LOWORD(lp), HIWORD(lp));
		return 0;
	case WM_SETFOCUS: focused = 1; term_focus(T, 1); schedule(); return 0;
	case WM_KILLFOCUS: focused = 0; term_focus(T, 0); schedule(); return 0;
	case WM_CHAR: charin((WCHAR)wp, 0); return 0;
	case WM_SYSCHAR: charin((WCHAR)wp, 1); return 0;
	case WM_IME_STARTCOMPOSITION:
		ime_position();
		break;
	case WM_MOUSEWHEEL: {
		POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
		ScreenToClient(h, &p);
		int x = (p.x - border) / cw, y = (p.y - border) / ch;
		int up = GET_WHEEL_DELTA_WPARAM(wp) > 0;
		if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) { setfontsize(fontsize + (up ? 1 : -1)); return 0; }
		int mods = (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT ? TM_SHIFT : 0) |
		           (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL ? TM_CTRL : 0);
		if (term_mouse(T, ME_PRESS, up ? 64 : 65, x, y, mods)) return 0;
		if (T->alt) { for (int i = 0; i < 3; i++) term_key(T, up ? TK_UP : TK_DOWN, 0); }
		else { term_scroll_view(T, up ? 3 : -3); schedule(); }
		return 0;
	}
	case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP:
	case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MOUSEMOVE:
		mouse(msg, wp, lp);
		return 0;
	case WM_DESTROY:
		if (pcon) pClosePC(pcon);
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(h, msg, wp, lp);
}

/* ---------- startup ---------- */

static WCHAR *build_cmdline(int argc, WCHAR **argv, int start)
{
	size_t len = 1;
	for (int i = start; i < argc; i++) len += wcslen(argv[i]) * 2 + 3;
	WCHAR *s = calloc(len, sizeof(WCHAR)), *p = s;
	for (int i = start; i < argc; i++) {
		int q = wcspbrk(argv[i], L" \t\"") != NULL || !*argv[i];
		if (i > start) *p++ = L' ';
		if (q) *p++ = L'"';
		for (WCHAR *c = argv[i]; *c; c++) { if (*c == L'"') *p++ = L'\\'; *p++ = *c; }
		if (q) *p++ = L'"';
	}
	*p = 0;
	return s;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
	(void)prev; (void)cmd;
	int argc, cols = cfg_cols, rows = cfg_rows;
	WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	WCHAR *cmdline = NULL, *title = L"nterm";

	MultiByteToWideChar(CP_UTF8, 0, cfg_font, -1, fontname, LF_FACESIZE);
	fontsize = cfg_fontsize;
	for (int i = 1; argv && i < argc; i++) {
		if (!wcscmp(argv[i], L"-e") && i + 1 < argc) { cmdline = build_cmdline(argc, argv, i + 1); break; }
		else if (!wcscmp(argv[i], L"-f") && i + 1 < argc) { wcsncpy(fontname, argv[++i], LF_FACESIZE - 1); }
		else if (!wcscmp(argv[i], L"-s") && i + 1 < argc) { fontsize = _wtoi(argv[++i]); if (fontsize < 4) fontsize = 12; }
		else if (!wcscmp(argv[i], L"-t") && i + 1 < argc) { title = argv[++i]; }
		else if (!wcscmp(argv[i], L"-g") && i + 1 < argc) {
			if (swscanf(argv[++i], L"%dx%d", &cols, &rows) != 2) { cols = cfg_cols; rows = cfg_rows; }
		} else {
			fatal(L"usage: nterm [-f font] [-s size] [-g COLSxROWS] [-t title] [-e command [args...]]");
		}
	}
	if (!cmdline) {
		WCHAR buf[MAX_PATH];
		const WCHAR *sh = cfg_shell;
		if (!sh || !*sh) sh = GetEnvironmentVariableW(L"COMSPEC", buf, MAX_PATH) ? buf : L"cmd.exe";
		cmdline = _wcsdup(sh);
	}

	/* per-monitor DPI awareness (Windows 10 1703+), falling back to system DPI */
	HMODULE u32 = GetModuleHandleW(L"user32.dll");
	typedef BOOL (WINAPI *SetCtx_t)(HANDLE);
	typedef UINT (WINAPI *GetDpiWin_t)(HWND);
	SetCtx_t setctx = (SetCtx_t)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
	GetDpiWin_t getdpi = (GetDpiWin_t)(void *)GetProcAddress(u32, "GetDpiForWindow");
	if (!setctx || !setctx((HANDLE)(INT_PTR)-4)) SetProcessDPIAware();
	HDC sdc = GetDC(NULL);
	dpi = GetDeviceCaps(sdc, LOGPIXELSY);
	ReleaseDC(NULL, sdc);

	InitializeCriticalSection(&lock);
	loadfonts();
	T = term_new(cols, rows, cfg_scrollback, ttywrite, NULL);
	if (!T) fatal(L"out of memory");
	term_set_colors(T, cfg_colors, cfg_fg, cfg_bg, cfg_cursor);

	WNDCLASSW wc;
	ZeroMemory(&wc, sizeof wc);
	wc.lpfnWndProc = wndproc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_IBEAM);
	wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
	wc.lpszClassName = L"nterm";
	RegisterClassW(&wc);

	RECT r = { 0, 0, 2 * border + cols * cw, 2 * border + rows * ch };
	AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
	hwnd = CreateWindowW(L"nterm", title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
	                     r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
	if (!hwnd) fatal(L"cannot create window");
	if (getdpi && (int)getdpi(hwnd) != dpi) { /* window opened on a monitor with another scale */
		dpi = getdpi(hwnd);
		loadfonts();
		RECT r2 = { 0, 0, 2 * border + cols * cw, 2 * border + rows * ch };
		AdjustWindowRect(&r2, WS_OVERLAPPEDWINDOW, FALSE);
		SetWindowPos(hwnd, NULL, 0, 0, r2.right - r2.left, r2.bottom - r2.top, SWP_NOMOVE | SWP_NOZORDER);
	}

	RECT cr;
	GetClientRect(hwnd, &cr);
	resize(cr.right, cr.bottom);
	if (!memdc) { ww = cr.right; wh = cr.bottom; makebuffer(); }
	spawn(cmdline);
	ShowWindow(hwnd, show);
	UpdateWindow(hwnd);

	MSG m;
	while (GetMessageW(&m, NULL, 0, 0) > 0) {
		if ((m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN) && keydown(m.wParam))
			continue;
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	if (proc) TerminateProcess(proc, 0);
	return 0;
}
