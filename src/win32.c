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
#include <tlhelp32.h>
#include <imm.h>
#include <shellapi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

#include "term.h"
#include "boxdraw.h"
#include "side.h"

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#define WM_PTY       (WM_APP + 1)
#define WM_CHILDEXIT (WM_APP + 2)
#define WM_GRAPH     (WM_APP + 3) /* git log output is ready */
#define WM_DIFF      (WM_APP + 4) /* git show output is ready */
#define WM_GITCHG    (WM_APP + 5) /* something changed under .git */
#define WM_DETAIL    (WM_APP + 6) /* the details of a clicked commit are ready */
#define TIMER_DRAW   1
#define TIMER_BLINK  2
#define TIMER_SIDE   3 /* re-read the side column data */
#define TIMER_GRAPH  4 /* look for changes in .git */
#define TIMER_MEMO   5 /* follow the AI session log */
#define OPEN_MAGIC   0x4e544f50 /* WM_COPYDATA from "nterm --open": cwd, path, line */

typedef void *PCON;
typedef HRESULT (WINAPI *CreatePC_t)(COORD, HANDLE, HANDLE, DWORD, PCON *);
typedef HRESULT (WINAPI *ResizePC_t)(PCON, COORD);
typedef void (WINAPI *ClosePC_t)(PCON);
typedef HRESULT (WINAPI *DwmSetAttr_t)(HWND, DWORD, LPCVOID, DWORD);
typedef struct { int l, r, t, b; } Margins;
typedef HRESULT (WINAPI *DwmExtend_t)(HWND, const Margins *);
static CreatePC_t pCreatePC;
static ResizePC_t pResizePC;
static ClosePC_t pClosePC;
static DwmSetAttr_t pDwmSet;
static DwmExtend_t pDwmExtend;

/* ---------- settings (nterm.ini) ---------- */

typedef struct {
	const WCHAR *name;
	unsigned c[16], fg, bg, cursor, sel, bar;
} Theme;

static const Theme themes[] = {
	{ L"dark",
	  { 0x2a2e38, 0xe5707a, 0x8cc775, 0xe8bf6a, 0x6aa8f0, 0xc58ae8, 0x5cc4c9, 0xc8ccd4,
	    0x5a6272, 0xf28b94, 0xa3d98d, 0xf2d08a, 0x8cbcf5, 0xd4a6f0, 0x7fd6da, 0xeef0f4 },
	  0xd6d9e0, 0x1a1c22, 0x8cbcf5, 0x34405a, 0x111216 },
	{ L"light",
	  { 0x2e3138, 0xc9373f, 0x3b8a2c, 0x946600, 0x2f6fcf, 0x9446c2, 0x14848a, 0xa9adb5,
	    0x6b707a, 0xde4a52, 0x4c9e3a, 0xb07d00, 0x4a86e0, 0xa95ed6, 0x1f9ea4, 0xffffff },
	  0x2e3138, 0xf7f7f5, 0x2f6fcf, 0xc9dcf7, 0xe4e4e1 },
};

static struct {
	WCHAR font[LF_FACESIZE], jpfont[LF_FACESIZE], shell[MAX_PATH], sideshell[MAX_PATH], editor[MAX_PATH];
	int size, side_size, pad, opacity, blink, cols, rows, scrollback, linespace;
	int left, right; /* side column widths, per mille of the window */
	unsigned c[16], fg, bg, cursor, sel, bar;
	WCHAR image[MAX_PATH];            /* a picture drawn faintly behind the main terminal */
	int img_alpha, img_size, img_pos; /* percent; percent of the column; 0 center, 1-4 corners */
	int glass, glass_alpha;           /* 0 none, 2 mica, 3 acrylic (DWM backdrop); background opacity */
} cfg;
static WCHAR inipath[MAX_PATH], userini[MAX_PATH]; /* userini: %APPDATA%\nterm\nterm.ini, read over inipath */

/* a setting: your own ini wins over the one next to the exe */
static void ini_str(const WCHAR *sec, const WCHAR *key, const WCHAR *def, WCHAR *out, DWORD n)
{
	WCHAR base[MAX_PATH];
	GetPrivateProfileStringW(sec, key, def, base, MAX_PATH, inipath);
	if (userini[0]) {
		GetPrivateProfileStringW(sec, key, base, out, n, userini);
	} else {
		wcsncpy(out, base, n - 1);
		out[n - 1] = 0;
	}
}

static int ini_int(const WCHAR *key, int def)
{
	int v = (int)GetPrivateProfileIntW(L"nterm", key, def, inipath);
	return userini[0] ? (int)GetPrivateProfileIntW(L"nterm", key, v, userini) : v;
}

/* a file setting: env vars expanded; a relative path is next to the ini it came from */
static void ini_file(const WCHAR *key, WCHAR *out)
{
	WCHAR v[MAX_PATH] = L"", e[MAX_PATH] = L"";
	const WCHAR *from = inipath;
	if (userini[0] && GetPrivateProfileStringW(L"nterm", key, L"", v, MAX_PATH, userini)) from = userini;
	else GetPrivateProfileStringW(L"nterm", key, L"", v, MAX_PATH, inipath);
	out[0] = 0;
	DWORD n = v[0] ? ExpandEnvironmentStringsW(v, e, MAX_PATH) : 0;
	if (!n || n > MAX_PATH) return;
	if (e[0] == L'\\' || e[0] == L'/' || (e[0] && e[1] == L':')) { wcscpy(out, e); return; }
	const WCHAR *sl = wcsrchr(from, L'\\');
	size_t k = sl ? (size_t)(sl - from) + 1 : 0;
	if (k + wcslen(e) >= MAX_PATH) return;
	wcsncpy(out, from, k);
	wcscpy(out + k, e);
}

static int parse_color(const WCHAR *s, unsigned *out)
{
	if (*s == L'#') s++;
	if (wcslen(s) != 6) return 0;
	WCHAR *e;
	unsigned long v = wcstoul(s, &e, 16);
	if (*e) return 0;
	*out = (unsigned)v;
	return 1;
}

static int font_exists(const WCHAR *name)
{
	LOGFONTW lf;
	ZeroMemory(&lf, sizeof lf);
	lf.lfHeight = 16;
	lf.lfCharSet = DEFAULT_CHARSET;
	wcsncpy(lf.lfFaceName, name, LF_FACESIZE - 1);
	HFONT f = CreateFontIndirectW(&lf);
	HDC dc = CreateCompatibleDC(NULL);
	HGDIOBJ old = SelectObject(dc, f);
	WCHAR got[LF_FACESIZE] = L"";
	GetTextFaceW(dc, LF_FACESIZE, got);
	SelectObject(dc, old);
	DeleteDC(dc);
	DeleteObject(f);
	return !_wcsicmp(got, name);
}

static void pick_font(WCHAR *dst, const WCHAR *const *cands)
{
	for (; *cands; cands++)
		if (font_exists(*cands)) { wcsncpy(dst, *cands, LF_FACESIZE - 1); return; }
	wcsncpy(dst, L"Consolas", LF_FACESIZE - 1);
}

static void load_settings(void)
{
	WCHAR v[256];

	/* nterm.ini next to the exe, then %APPDATA%\nterm\nterm.ini over it (your own settings) */
	GetModuleFileNameW(NULL, inipath, MAX_PATH);
	WCHAR *slash = wcsrchr(inipath, L'\\');
	if (slash) wcscpy(slash + 1, L"nterm.ini");
	DWORD an = GetEnvironmentVariableW(L"APPDATA", userini, MAX_PATH - 20);
	if (an && an < MAX_PATH - 20) wcscat(userini, L"\\nterm\\nterm.ini");
	else userini[0] = 0;
	if (userini[0] && GetFileAttributesW(userini) == INVALID_FILE_ATTRIBUTES) userini[0] = 0;
	if (GetFileAttributesW(inipath) == INVALID_FILE_ATTRIBUTES) {
		if (userini[0]) wcscpy(inipath, userini);
		else inipath[0] = 0;
		userini[0] = 0;
	}
#define INI_STR(key, def, out, n) ini_str(L"nterm", key, def, out, n)
#define INI_INT(key, def) ini_int(key, def)

	static const WCHAR *const fonts[] = { L"Cascadia Mono", L"Consolas", L"MS Gothic", NULL };
	static const WCHAR *const jpfonts[] = { L"BIZ UDGothic", L"Yu Gothic", L"Meiryo", L"MS Gothic", NULL };
	INI_STR(L"font", L"", cfg.font, LF_FACESIZE);
	if (!cfg.font[0]) pick_font(cfg.font, fonts);
	INI_STR(L"font_jp", L"", cfg.jpfont, LF_FACESIZE);
	if (!cfg.jpfont[0]) pick_font(cfg.jpfont, jpfonts);
	INI_STR(L"shell", L"", cfg.shell, MAX_PATH);
	INI_STR(L"side_shell", L"powershell.exe -NoLogo", cfg.sideshell, MAX_PATH);
	INI_STR(L"editor", L"", cfg.editor, MAX_PATH);
	cfg.size = INI_INT(L"size", 12);
	cfg.side_size = INI_INT(L"side_size", 0);
	cfg.pad = INI_INT(L"padding", 8);
	cfg.opacity = INI_INT(L"opacity", 100);
	cfg.blink = INI_INT(L"cursor_blink", 1);
	cfg.cols = INI_INT(L"cols", 100);
	cfg.rows = INI_INT(L"rows", 30);
	cfg.scrollback = INI_INT(L"scrollback", 10000);
	cfg.linespace = INI_INT(L"line_spacing", 2);
	if (cfg.size < 5 || cfg.size > 72) cfg.size = 12;
	if (cfg.side_size < 5 || cfg.side_size > 72) cfg.side_size = cfg.size * 2 / 3 < 5 ? 5 : cfg.size * 2 / 3; /* 0: 2/3 of size */
	if (cfg.opacity < 20 || cfg.opacity > 100) cfg.opacity = 100;
	if (cfg.cols < 10) cfg.cols = 100;
	if (cfg.rows < 3) cfg.rows = 30;
	if (cfg.pad < 0 || cfg.pad > 100) cfg.pad = 8;
	if (cfg.linespace < 0 || cfg.linespace > 20) cfg.linespace = 2;

	/* a picture behind the main terminal, and a see-through background */
	static const WCHAR *const places[] = { L"center", L"top-left", L"top-right", L"bottom-left", L"bottom-right" };
	ini_file(L"background_image", cfg.image);
	cfg.img_alpha = INI_INT(L"background_image_opacity", 12);
	cfg.img_size = INI_INT(L"background_image_size", 45);
	if (cfg.img_alpha < 1 || cfg.img_alpha > 100) cfg.img_alpha = 12;
	if (cfg.img_size < 5 || cfg.img_size > 100) cfg.img_size = 45;
	INI_STR(L"background_image_position", L"bottom-right", v, 256);
	cfg.img_pos = 4;
	for (int i = 0; i < 5; i++)
		if (!_wcsicmp(v, places[i])) cfg.img_pos = i;
	INI_STR(L"glass", L"none", v, 256);
	cfg.glass = !_wcsicmp(v, L"acrylic") ? 3 : !_wcsicmp(v, L"mica") ? 2 : 0;
	cfg.glass_alpha = INI_INT(L"glass_opacity", 75);
	if (cfg.glass_alpha < 0 || cfg.glass_alpha > 100) cfg.glass_alpha = 75;

	/* layout=left:main:right, e.g. 2:6:2 */
	int la = 2, lb = 6, lc = 2;
	INI_STR(L"layout", L"2:6:2", v, 256);
	if (swscanf(v, L"%d:%d:%d", &la, &lb, &lc) != 3 || la < 0 || lb <= 0 || lc < 0) { la = 2; lb = 6; lc = 2; }
	cfg.left = la * 1000 / (la + lb + lc);
	cfg.right = lc * 1000 / (la + lb + lc);

	INI_STR(L"theme", L"dark", v, 256);
	const Theme *th = &themes[0];
	for (size_t i = 0; i < sizeof themes / sizeof *themes; i++)
		if (!_wcsicmp(v, themes[i].name)) th = &themes[i];
	memcpy(cfg.c, th->c, sizeof cfg.c);
	cfg.fg = th->fg; cfg.bg = th->bg; cfg.cursor = th->cursor; cfg.sel = th->sel; cfg.bar = th->bar;

	/* [colors] overrides */
	static const WCHAR *const names[] = { L"foreground", L"background", L"cursor", L"selection", L"tabbar" };
	unsigned *slots[] = { &cfg.fg, &cfg.bg, &cfg.cursor, &cfg.sel, &cfg.bar };
	for (int i = 0; i < 5; i++)
		{ ini_str(L"colors", names[i], L"", v, 256); if (v[0]) parse_color(v, slots[i]); }
	for (int i = 0; i < 16; i++) {
		WCHAR key[16];
		_snwprintf(key, 16, L"color%d", i);
		key[15] = 0;
		{ ini_str(L"colors", key, L"", v, 256); if (v[0]) parse_color(v, &cfg.c[i]); }
	}
#undef INI_STR
#undef INI_INT
}

/* ---------- state ---------- */

typedef struct {
	int id;
	Term *t;
	PCON pc;
	HANDLE pin, pout, proc, rth, wth;
	CRITICAL_SECTION lock;
	char *buf;
	size_t len, cap;
	int posted;
	int x, y, w, h; /* area in the window, padding included */
	int lastcy;     /* cursor row at the last render */
	int pty;        /* a process is attached */
	int dead;       /* its process has exited (right terminal: Enter starts it again) */
} Pane;

/* one window = one project. The main terminal sits between two side columns; the right column
 * has tabs: a second terminal, the AI memo and the commit graph (a terminal fed by git log) */
static Pane *mainp, *rtermp, *diffp, *thinkp, *toolp; /* thinkp / toolp: the AI memo tab */
static Pane *edp; /* the editor (vim) laid over the main column by "nterm --open"; NULL when closed */
#define NPANES 6
static Pane *focusp; /* gets the keyboard */
static Pane *DP;     /* the pane being drawn */
static Pane *selp;   /* the pane of the last mouse selection */
static int rtab, rvis, tbh; /* right tab (0 terminal, 1 AI memo, 2 graph), right column shown, tab strip height */
static int nextid = 1;
#define T (focusp->t)

static HWND hwnd;
static HDC memdc;
static HBITMAP membmp;
static HFONT font[2], jpfont[2], uifont, uibold, gfont; /* gfont: the commit list */
static int cw, ch, ascent, ww, wh, pad, dpi = 96, fontsize;
/* the main column and the right column have their own font size; font / jpfont / cw / ch / ascent
 * above are the face of the pane being drawn (usepane switches them) */
typedef struct { HFONT font[2], jpfont[2]; int cw, ch, ascent; } Face;
static Face face[2]; /* 0 main column (size), 1 right column (side_size) */
static int mx, mw; /* main column: x and width in pixels; left is [0,mx), right is [mx+mw,ww) */
static int lay_l, lay_r, dragging; /* side widths (per mille); divider being dragged: 1 left, 2 right */
static int timer_on, focused = 1, selecting, nclicks, blink_on = 1, opacity = 100;
static DWORD lastclick;
static WCHAR hisur;
static uint8_t cov[65536]; /* glyph coverage of the main font: 0 unknown, 1 yes, 2 no */
static WCHAR *startcmd;

static void fatal(const WCHAR *msg)
{
	MessageBoxW(NULL, msg, L"nterm", MB_ICONERROR);
	ExitProcess(1);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static COLORREF cref(uint32_t rgb) { return RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255); }

static void fillrect(int x, int y, int w, int h, uint32_t rgb)
{
	RECT r = { x, y, x + w, y + h };
	SetDCBrushColor(memdc, cref(rgb));
	FillRect(memdc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}

/* ---------- background picture and glass ---------- */

static uint32_t *pix;                         /* memdc's pixels, 0xXXRRGGBB, top-down */
static HDC bgdc;                              /* the default background with the picture in it */
static HBITMAP bgbmp;
static uint32_t *bgpix;
static HDC outdc;                             /* glass: memdc's pixels with alpha, sent to the window */
static HBITMAP outbmp;
static uint32_t *outpix;

static HBITMAP mkdib(int w, int h, uint32_t **bits)
{
	BITMAPINFO bi;
	void *p = NULL;
	ZeroMemory(&bi, sizeof bi);
	bi.bmiHeader.biSize = sizeof bi.bmiHeader;
	bi.bmiHeader.biWidth = w > 0 ? w : 1;
	bi.bmiHeader.biHeight = -(h > 0 ? h : 1); /* top-down */
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	HBITMAP b = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &p, NULL, 0);
	*bits = b ? p : NULL;
	return b;
}

/* GDI+ flat API, loaded at run time (PNG / JPEG decoding and smooth scaling) */
typedef struct { UINT32 version; void *debug; BOOL nothread, nocodecs; } GpStartup;
typedef int (WINAPI *GpStartup_t)(ULONG_PTR *, const GpStartup *, void *);
typedef int (WINAPI *GpFromFile_t)(const WCHAR *, void **);
typedef int (WINAPI *GpSize_t)(void *, UINT *);
typedef int (WINAPI *GpFromScan0_t)(INT, INT, INT, INT, BYTE *, void **);
typedef int (WINAPI *GpContext_t)(void *, void **);
typedef int (WINAPI *GpInterp_t)(void *, int);
typedef int (WINAPI *GpDraw_t)(void *, void *, INT, INT, INT, INT);
typedef int (WINAPI *GpFree_t)(void *);
static struct {
	void *img;
	UINT w, h;
	GpFromScan0_t fromscan0;
	GpContext_t context;
	GpInterp_t interp;
	GpDraw_t draw;
	GpFree_t freegfx, freeimg;
} gp;

static void load_picture(void)
{
	ULONG_PTR token;
	GpStartup in = { 1, NULL, FALSE, FALSE };
	if (!cfg.image[0]) return;
	HMODULE m = LoadLibraryW(L"gdiplus.dll");
	if (!m) return;
	GpStartup_t start = (GpStartup_t)(void *)GetProcAddress(m, "GdiplusStartup");
	GpFromFile_t fromfile = (GpFromFile_t)(void *)GetProcAddress(m, "GdipLoadImageFromFile");
	GpSize_t width = (GpSize_t)(void *)GetProcAddress(m, "GdipGetImageWidth");
	GpSize_t height = (GpSize_t)(void *)GetProcAddress(m, "GdipGetImageHeight");
	gp.fromscan0 = (GpFromScan0_t)(void *)GetProcAddress(m, "GdipCreateBitmapFromScan0");
	gp.context = (GpContext_t)(void *)GetProcAddress(m, "GdipGetImageGraphicsContext");
	gp.interp = (GpInterp_t)(void *)GetProcAddress(m, "GdipSetInterpolationMode");
	gp.draw = (GpDraw_t)(void *)GetProcAddress(m, "GdipDrawImageRectI");
	gp.freegfx = (GpFree_t)(void *)GetProcAddress(m, "GdipDeleteGraphics");
	gp.freeimg = (GpFree_t)(void *)GetProcAddress(m, "GdipDisposeImage");
	if (!start || !fromfile || !width || !height || !gp.fromscan0 || !gp.context || !gp.interp || !gp.draw ||
	    !gp.freegfx || !gp.freeimg || start(&token, &in, NULL) != 0)
		return;
	if (fromfile(cfg.image, &gp.img) != 0) { gp.img = NULL; return; }
	if (width(gp.img, &gp.w) != 0 || height(gp.img, &gp.h) != 0 || !gp.w || !gp.h) {
		gp.freeimg(gp.img);
		gp.img = NULL;
	}
}

/* the background layer: cfg.bg everywhere, the picture faintly in a corner of the main column */
static void build_bg(int mx0, int mw0)
{
	if (!gp.img || ww <= 0 || wh <= 0) return;
	if (!bgdc) bgdc = CreateCompatibleDC(NULL);
	HBITMAP nb = mkdib(ww, wh, &bgpix);
	if (!nb || !bgdc) { if (nb) DeleteObject(nb); bgpix = NULL; return; }
	SelectObject(bgdc, nb);
	if (bgbmp) DeleteObject(bgbmp);
	bgbmp = nb;
	for (long long i = 0, n = (long long)ww * wh; i < n; i++) bgpix[i] = cfg.bg;

	int side = (mw0 < wh ? mw0 : wh) * cfg.img_size / 100, m = pad * 3;
	int dw = gp.w >= gp.h ? side : (int)((long long)side * gp.w / gp.h);
	int dh = gp.w >= gp.h ? (int)((long long)side * gp.h / gp.w) : side;
	if (dw < 8 || dh < 8) return;
	int x = cfg.img_pos == 1 || cfg.img_pos == 3 ? mx0 + m : cfg.img_pos == 0 ? mx0 + (mw0 - dw) / 2 : mx0 + mw0 - dw - m;
	int y = cfg.img_pos == 1 || cfg.img_pos == 2 ? m : cfg.img_pos == 0 ? (wh - dh) / 2 : wh - dh - m;

	/* scale it smoothly into premultiplied ARGB, then lay it over the background */
	uint32_t *src = calloc((size_t)dw * dh, 4);
	void *bmp = NULL, *g = NULL;
	if (!src) return;
	if (gp.fromscan0(dw, dh, dw * 4, 0xE200B /* PixelFormat32bppPARGB */, (BYTE *)src, &bmp) == 0) {
		if (gp.context(bmp, &g) == 0) {
			gp.interp(g, 7); /* high quality bicubic */
			gp.draw(g, gp.img, 0, 0, dw, dh);
			gp.freegfx(g);
		}
		gp.freeimg(bmp);
	}
	int k = cfg.img_alpha * 255 / 100;
	for (int j = 0; j < dh; j++) {
		if (y + j < 0 || y + j >= wh) continue;
		for (int i = 0; i < dw; i++) {
			if (x + i < 0 || x + i >= ww) continue;
			uint32_t s = src[(size_t)j * dw + i], *d = &bgpix[(size_t)(y + j) * ww + x + i];
			int a = (int)(s >> 24) * k / 255, out = 0;
			if (!a) continue;
			for (int sh = 0; sh <= 16; sh += 8) {
				int dc = (int)(*d >> sh & 255), sc = (int)(s >> sh & 255) * k / 255;
				out |= (sc + dc * (255 - a) / 255) << sh;
			}
			*d = (uint32_t)out;
		}
	}
	free(src);
}

/* paint the default background (the picture shows through it) */
static void fillbg(int x, int y, int w, int h)
{
	if (bgpix) BitBlt(memdc, x, y, w, h, bgdc, x, y, SRCCOPY);
	else fillrect(x, y, w, h, cfg.bg);
}

/* glass: Windows 11 draws a blurred backdrop behind the window; background pixels let it through */
static void setup_glass(void)
{
	Margins all = { -1, -1, -1, -1 }, none = { 0, 0, 0, 0 };
	int type = cfg.glass;
	if (!cfg.glass) return;
	if (!pDwmSet || !pDwmExtend || pDwmExtend(hwnd, &all) != S_OK ||
	    pDwmSet(hwnd, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &type, sizeof type) != S_OK) {
		if (pDwmExtend) pDwmExtend(hwnd, &none);
		cfg.glass = 0; /* Windows 10: no backdrop, so stay opaque */
	}
}

/* copy a part of memdc to the window; with glass, background pixels get alpha */
static void present(HDC dc, int x0, int y0, int x1, int y1)
{
	if (!cfg.glass || !pix || !outpix) {
		BitBlt(dc, x0, y0, x1 - x0, y1 - y0, memdc, x0, y0, SRCCOPY);
		return;
	}
	unsigned ab = (unsigned)cfg.glass_alpha * 255 / 100, as = ab + (255 - ab) / 4; /* the side columns a bit denser */
	uint32_t bg = cfg.bg & 0xffffff, bar = cfg.bar & 0xffffff;
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > ww) x1 = ww;
	if (y1 > wh) y1 = wh;
	for (int y = y0; y < y1; y++) {
		const uint32_t *s = pix + (size_t)y * ww, *b = bgpix ? bgpix + (size_t)y * ww : NULL;
		uint32_t *d = outpix + (size_t)y * ww;
		for (int x = x0; x < x1; x++) {
			uint32_t c = s[x] & 0xffffff;
			unsigned a = c == bg || (b && c == b[x]) ? ab : c == bar ? as : 255;
			if (a == 255) { d[x] = c | 0xff000000u; continue; }
			d[x] = a << 24 | ((c >> 16 & 255) * a / 255) << 16 | ((c >> 8 & 255) * a / 255) << 8 | (c & 255) * a / 255;
		}
	}
	BitBlt(dc, x0, y0, x1 - x0, y1 - y0, outdc, x0, y0, SRCCOPY);
}

static Pane *findpane(int id)
{
	Pane *ps[NPANES] = { mainp, rtermp, diffp, thinkp, toolp, edp };
	for (int i = 0; i < NPANES; i++)
		if (ps[i] && ps[i]->id == id) return ps[i];
	return NULL;
}

/* ---------- pty ---------- */

static void ttywrite(void *ud, const char *s, size_t n)
{
	Pane *tb = ud;
	if (!tb->pty || tb->dead) return; /* the graph, or a terminal whose process has gone */
	while (n > 0) {
		DWORD w = 0;
		if (!WriteFile(tb->pin, s, (DWORD)n, &w, NULL)) return;
		s += w; n -= w;
	}
}

static void resetblink(void)
{
	blink_on = 1;
	if (cfg.blink && hwnd) SetTimer(hwnd, TIMER_BLINK, 530, NULL);
}

static void sendstr(const char *s, size_t n)
{
	if (T->scroll) { T->scroll = 0; term_dirty_all(T); }
	resetblink();
	ttywrite(focusp, s, n);
}

static DWORD WINAPI reader(LPVOID arg)
{
	Pane *tb = arg;
	char *b = malloc(65536);
	DWORD n;
	while (b && ReadFile(tb->pout, b, 65536, &n, NULL) && n) {
		EnterCriticalSection(&tb->lock);
		if (tb->len + n > tb->cap) {
			tb->cap = (tb->len + n) * 2;
			tb->buf = realloc(tb->buf, tb->cap);
		}
		memcpy(tb->buf + tb->len, b, n);
		tb->len += n;
		int post = !tb->posted;
		tb->posted = 1;
		LeaveCriticalSection(&tb->lock);
		if (post) PostMessageW(hwnd, WM_PTY, (WPARAM)tb->id, 0);
	}
	free(b);
	return 0;
}

static DWORD WINAPI waiter(LPVOID arg)
{
	Pane *tb = arg;
	WaitForSingleObject(tb->proc, INFINITE);
	PostMessageW(hwnd, WM_CHILDEXIT, (WPARAM)tb->id, 0);
	return 0;
}

static int spawn(Pane *tb, const WCHAR *cmd, const WCHAR *dir)
{
	HANDLE inR, inW, outR, outW;
	if (!CreatePipe(&inR, &inW, NULL, 0)) return 0;
	if (!CreatePipe(&outR, &outW, NULL, 0)) { CloseHandle(inR); CloseHandle(inW); return 0; }
	COORD sz = { (SHORT)tb->t->cols, (SHORT)tb->t->rows };
	if (FAILED(pCreatePC(sz, inR, outW, 0, &tb->pc))) return 0;
	CloseHandle(inR);
	CloseHandle(outW);
	tb->pin = inW; tb->pout = outR;

	STARTUPINFOEXW si;
	PROCESS_INFORMATION pi;
	SIZE_T asz = 0;
	ZeroMemory(&si, sizeof si);
	si.StartupInfo.cb = sizeof si;
	InitializeProcThreadAttributeList(NULL, 1, 0, &asz);
	si.lpAttributeList = HeapAlloc(GetProcessHeap(), 0, asz);
	if (!si.lpAttributeList || !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &asz) ||
	    !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
	                               tb->pc, sizeof tb->pc, NULL, NULL))
		return 0;
	WCHAR *line = _wcsdup(cmd); /* CreateProcessW may modify it */
	BOOL ok = CreateProcessW(NULL, line, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
	                         NULL, dir, &si.StartupInfo, &pi);
	free(line);
	DeleteProcThreadAttributeList(si.lpAttributeList);
	HeapFree(GetProcessHeap(), 0, si.lpAttributeList);
	if (!ok) {
		pClosePC(tb->pc);
		CloseHandle(tb->pin); CloseHandle(tb->pout);
		return 0;
	}
	CloseHandle(pi.hThread);
	tb->proc = pi.hProcess;
	tb->pty = 1;
	tb->dead = 0;
	tb->rth = CreateThread(NULL, 0, reader, tb, 0, NULL);
	tb->wth = CreateThread(NULL, 0, waiter, tb, 0, NULL);
	return 1;
}

static void drain(Pane *tb)
{
	char *data;
	size_t n;
	EnterCriticalSection(&tb->lock);
	data = tb->buf; n = tb->len;
	tb->buf = NULL; tb->len = tb->cap = 0; tb->posted = 0;
	LeaveCriticalSection(&tb->lock);
	if (n) term_write(tb->t, data, n);
	free(data);
}

/* ---------- fonts ---------- */

static HFONT mkfont(const WCHAR *name, int px, int bold)
{
	return CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
	                   OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, name);
}

/* the cells of one face; cw / ch / ascent of the other globals are not touched */
static void mkface(Face *f, int pt)
{
	int px = MulDiv(pt, dpi, 72);
	for (int i = 0; i < 2; i++) {
		if (f->font[i]) DeleteObject(f->font[i]);
		if (f->jpfont[i]) DeleteObject(f->jpfont[i]);
		f->font[i] = mkfont(cfg.font, px, i);
		f->jpfont[i] = mkfont(cfg.jpfont, px, i);
		if (!f->font[i] || !f->jpfont[i]) fatal(L"cannot create font");
	}
	HDC tmp = CreateCompatibleDC(NULL);
	HGDIOBJ old = SelectObject(tmp, f->font[0]);
	TEXTMETRICW tm;
	SIZE s;
	GetTextMetricsW(tmp, &tm);
	GetTextExtentPoint32W(tmp, L"0", 1, &s);
	SelectObject(tmp, old);
	DeleteDC(tmp);
	int ls = MulDiv(cfg.linespace, dpi, 96);
	f->cw = s.cx > 0 ? s.cx : tm.tmAveCharWidth;
	f->ch = tm.tmHeight + ls;
	f->ascent = tm.tmAscent + ls / 2;
}

static void useface(int i)
{
	const Face *f = &face[i];
	font[0] = f->font[0]; font[1] = f->font[1];
	jpfont[0] = f->jpfont[0]; jpfont[1] = f->jpfont[1];
	cw = f->cw; ch = f->ch; ascent = f->ascent;
}

/* the panes in the right column take the smaller face */
static int sidep(const Pane *p) { return p && p != mainp && p != edp; }
static const Face *pface(const Pane *p) { return &face[sidep(p)]; }

/* draw into p from now on (gx / gy / drawrow measure with its face) */
static void usepane(Pane *p)
{
	DP = p;
	useface(sidep(p));
}

static void loadfonts(void)
{
	mkface(&face[0], fontsize);
	mkface(&face[1], cfg.side_size);
	useface(0);
	if (uifont) DeleteObject(uifont);
	if (uibold) DeleteObject(uibold);
	uibold = CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
	                     OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
	uifont = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
	                     OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
	if (gfont) DeleteObject(gfont);
	gfont = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
	                    OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
	memset(cov, 0, sizeof cov); /* same face names at both sizes: one coverage table */
	pad = MulDiv(cfg.pad, dpi, 96);
}

static int has_glyph(uint32_t cp)
{
	if (cp >= 0x10000) return 0;
	if (cp < 0x80) return 1;
	if (!cov[cp]) {
		WCHAR c = (WCHAR)cp;
		WORD gi = 0xffff;
		SelectObject(memdc, font[0]);
		GetGlyphIndicesW(memdc, &c, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS);
		cov[cp] = gi == 0xffff ? 2 : 1;
	}
	return cov[cp] == 1;
}

static int towide(uint32_t cp, WCHAR *w)
{
	if (cp >= 0x10000) {
		cp -= 0x10000;
		w[0] = (WCHAR)(0xd800 + (cp >> 10));
		w[1] = (WCHAR)(0xdc00 + (cp & 0x3ff));
		return 2;
	}
	w[0] = (WCHAR)cp;
	return 1;
}

/* ---------- drawing ---------- */

static int gx(int x) { return DP->x + pad + x * cw; }
static int gy(int y) { return DP->y + pad + y * ch; }

/* box drawing (U+2500..257F) and block elements (U+2580..259F) are drawn as shapes so that
 * they fill the cell exactly and connect across lines, whatever the font and line spacing */
static int special(uint32_t cp)
{
	return (cp >= 0x2500 && cp <= 0x257f && boxarms[cp - 0x2500]) || (cp >= 0x2580 && cp <= 0x259f);
}

static uint32_t mix(uint32_t a, uint32_t b, int pct) /* pct of a */
{
	uint32_t r = 0;
	for (int s = 0; s <= 16; s += 8)
		r |= (((a >> s & 255) * pct + (b >> s & 255) * (100 - pct)) / 100) << s;
	return r;
}

static int armthick(int wt, int lt) { return wt == 2 ? lt * 2 + (lt == 1) : wt == 3 ? lt * 3 : lt; }

static void bline(int vert, int c, int a, int b, int t, int dbl, int lt, uint32_t fg)
{
	int o = c - t / 2;
	if (vert) {
		if (dbl) { fillrect(o, a, lt, b - a, fg); fillrect(o + t - lt, a, lt, b - a, fg); }
		else fillrect(o, a, t, b - a, fg);
	} else {
		if (dbl) { fillrect(a, o, b - a, lt, fg); fillrect(a, o + t - lt, b - a, lt, fg); }
		else fillrect(a, o, b - a, t, fg);
	}
}

static void drawspecial(uint32_t cp, int x0, int y0, int w, uint32_t fg, uint32_t bg)
{
	int h = ch;
	if (cp >= 0x2580) {
		static const unsigned char quad[10] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 }; /* 1 UL 2 UR 4 LL 8 LR */
		int n;
		switch (cp) {
		case 0x2580: fillrect(x0, y0, w, h / 2, fg); return;
		case 0x2590: fillrect(x0 + w / 2, y0, w - w / 2, h, fg); return;
		case 0x2591: fillrect(x0, y0, w, h, mix(fg, bg, 25)); return;
		case 0x2592: fillrect(x0, y0, w, h, mix(fg, bg, 50)); return;
		case 0x2593: fillrect(x0, y0, w, h, mix(fg, bg, 75)); return;
		case 0x2594: fillrect(x0, y0, w, h / 8 ? h / 8 : 1, fg); return;
		case 0x2595: n = w / 8 ? w / 8 : 1; fillrect(x0 + w - n, y0, n, h, fg); return;
		}
		if (cp <= 0x2588) { n = h * (int)(cp - 0x2580) / 8; fillrect(x0, y0 + h - n, w, n, fg); return; }
		if (cp <= 0x258f) { n = w * (int)(0x2590 - cp) / 8; fillrect(x0, y0, n, h, fg); return; }
		n = quad[cp - 0x2596];
		if (n & 1) fillrect(x0, y0, w / 2, h / 2, fg);
		if (n & 2) fillrect(x0 + w / 2, y0, w - w / 2, h / 2, fg);
		if (n & 4) fillrect(x0, y0 + h / 2, w / 2, h - h / 2, fg);
		if (n & 8) fillrect(x0 + w / 2, y0 + h / 2, w - w / 2, h - h / 2, fg);
		return;
	}
	int a = boxarms[cp - 0x2500], lt = MulDiv(1, dpi, 96);
	int u = a & 3, r = a >> 2 & 3, d = a >> 4 & 3, l = a >> 6 & 3;
	int tu = armthick(u, lt), tr = armthick(r, lt), td = armthick(d, lt), tl = armthick(l, lt);
	int mx = x0 + w / 2, my = y0 + h / 2;
	int hmax = (l || r) ? (tl > tr ? tl : tr) : 0, vmax = (u || d) ? (tu > td ? tu : td) : 0;
	if (u) bline(1, mx, y0, my + (hmax + 1) / 2, tu, u == 3, lt, fg);
	if (d) bline(1, mx, my - hmax / 2, y0 + h, td, d == 3, lt, fg);
	if (l) bline(0, my, x0, mx + (vmax + 1) / 2, tl, l == 3, lt, fg);
	if (r) bline(0, my, mx - vmax / 2, x0 + w, tr, r == 3, lt, fg);
}

static void drawglyph(uint32_t cp, int x, int y, int cells, int bold, uint32_t fg, uint32_t bg)
{
	WCHAR w[2];
	if (special(cp)) { drawspecial(cp, gx(x), gy(y), cells * cw, fg, bg); return; }
	int n = towide(cp, w), px = gx(x);
	SelectObject(memdc, has_glyph(cp) ? font[bold] : jpfont[bold]);
	SetTextColor(memdc, cref(fg));
	if (cells == 2) { /* center wide glyphs in their two cells */
		SIZE s;
		if (GetTextExtentPoint32W(memdc, w, n, &s) && s.cx < 2 * cw) px += (2 * cw - s.cx) / 2;
	}
	ExtTextOutW(memdc, px, gy(y) + ascent, 0, NULL, w, n, NULL);
}

static void drawrow(int y)
{
	static uint32_t *fgs, *bgs;
	static WCHAR *wb;
	static INT *dx;
	static int cap;
	int n, cols = DP->t->cols, py = gy(y);
	const Cell *l = term_line(DP->t, y, &n);
	Cell blankc = { ' ', COL_DEFFG, COL_DEFBG, 0 };

	if (cap < cols) {
		cap = cols;
		fgs = realloc(fgs, cap * sizeof *fgs);
		bgs = realloc(bgs, cap * sizeof *bgs);
		wb = realloc(wb, cap * sizeof *wb);
		dx = realloc(dx, cap * sizeof *dx);
		if (!fgs || !bgs || !wb || !dx) fatal(L"out of memory");
	}
	for (int x = 0; x < cols; x++)
		term_cell_colors(DP->t, x < n ? &l[x] : &blankc, x, y, &fgs[x], &bgs[x]);

	/* the pane's padding takes the default background */
	fillbg(DP->x, py, pad, ch);
	fillbg(gx(cols), py, DP->x + DP->w - gx(cols), ch);
	for (int x = 0; x < cols;) {
		int e = x + 1;
		while (e < cols && bgs[e] == bgs[x]) e++;
		if (bgs[x] == cfg.bg) fillbg(gx(x), py, (e - x) * cw, ch);
		else fillrect(gx(x), py, (e - x) * cw, ch, bgs[x]);
		x = e;
	}

	/* narrow glyphs of the main font are batched; wide and fallback glyphs drawn one by one */
	for (int x = 0; x < cols && x < n;) {
		const Cell *c = &l[x];
		if (c->attr & (A_WDUMMY | A_INVISIBLE) || c->cp == ' ' || c->cp == 0) { x++; continue; }
		int bold = !!(c->attr & A_BOLD);
		if ((c->attr & A_WIDE) || special(c->cp) || !has_glyph(c->cp)) {
			drawglyph(c->cp, x, y, c->attr & A_WIDE ? 2 : 1, bold, fgs[x], bgs[x]);
			x++;
			continue;
		}
		int start = x, k = 0;
		uint32_t fg = fgs[x];
		while (x < cols && x < n) {
			const Cell *d = &l[x];
			if (fgs[x] != fg || !!(d->attr & A_BOLD) != bold || (d->attr & (A_WIDE | A_WDUMMY | A_INVISIBLE)))
				break;
			uint32_t cp = d->cp ? d->cp : ' ';
			if (special(cp) || !has_glyph(cp)) break;
			wb[k] = (WCHAR)cp; dx[k++] = cw;
			x++;
		}
		SelectObject(memdc, font[bold]);
		SetTextColor(memdc, cref(fg));
		ExtTextOutW(memdc, gx(start), py + ascent, 0, NULL, wb, k, dx);
	}

	int th = dpi >= 144 ? 2 : 1;
	for (int x = 0; x < n && x < cols; x++) {
		if (!(l[x].attr & (A_UNDERLINE | A_STRUCK))) continue;
		int w = l[x].attr & A_WIDE ? 2 * cw : cw;
		if (l[x].attr & A_UNDERLINE) fillrect(gx(x), py + ascent + th + 1, w, th, fgs[x]);
		if (l[x].attr & A_STRUCK) fillrect(gx(x), py + ascent * 2 / 3, w, th, fgs[x]);
	}
}

static void drawcursor(void)
{
	if (!term_cursor_visible(DP->t)) return;
	int x = DP->t->cx, y = DP->t->cy, px = gx(x), py = gy(y);
	const Cell *c = &DP->t->line[y][x];
	int w = c->attr & A_WIDE ? 2 * cw : cw, th = MulDiv(2, dpi, 96);
	if (!focused || DP != focusp) {
		RECT r = { px, py, px + w, py + ch };
		SetDCBrushColor(memdc, cref(DP->t->curcol));
		FrameRect(memdc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
		return;
	}
	if (cfg.blink && !blink_on) return;
	if (DP->t->cursorshape == CUR_BAR) {
		fillrect(px, py, th, ch, DP->t->curcol);
	} else if (DP->t->cursorshape == CUR_UNDERLINE) {
		fillrect(px, py + ch - th, w, th, DP->t->curcol);
	} else {
		fillrect(px, py, w, ch, DP->t->curcol);
		if (c->cp != ' ' && c->cp && !(c->attr & A_WDUMMY))
			drawglyph(c->cp, x, y, c->attr & A_WIDE ? 2 : 1, !!(c->attr & A_BOLD), term_rgb(DP->t, COL_DEFBG), DP->t->curcol);
	}
}

/* ---------- left column: project and usage limits ---------- */

static struct {
	WCHAR dir[MAX_PATH];   /* the folder nterm was started in */
	WCHAR repo[MAX_PATH];  /* repository (or folder) name */
	WCHAR branch[256];
	WCHAR gitdir[MAX_PATH], common[MAX_PATH]; /* this work tree's git dir, and the shared one */
	Usage claude, codex;
	int hclaude, hcodex;
	long long claude_at;   /* when statusline-last.json was written, unix seconds */
} side;

static long long ft2unix(FILETIME ft)
{
	ULARGE_INTEGER u;
	u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
	return (long long)(u.QuadPart / 10000000ULL) - 11644473600LL;
}

/* read a whole file (or its last `tail` bytes), NUL terminated. Other programs may be writing it */
static char *slurp(const WCHAR *path, DWORD tail, long long *mtime)
{
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return NULL;
	LARGE_INTEGER sz;
	FILETIME ft;
	char *b = NULL;
	if (GetFileSizeEx(f, &sz)) {
		LONGLONG n = sz.QuadPart;
		DWORD got = 0;
		if (n > tail) {
			LARGE_INTEGER off;
			off.QuadPart = n - tail;
			SetFilePointerEx(f, off, NULL, FILE_BEGIN);
			n = tail;
		}
		if ((b = malloc((size_t)n + 1)) != NULL) {
			if (!ReadFile(f, b, (DWORD)n, &got, NULL)) got = 0;
			b[got] = 0;
		}
	}
	if (mtime && GetFileTime(f, NULL, NULL, &ft)) *mtime = ft2unix(ft);
	CloseHandle(f);
	return b;
}

static void u2w(const char *s, WCHAR *out, int n)
{
	if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n)) out[0] = 0;
	out[n - 1] = 0;
}

/* %ENV% if set, otherwise %USERPROFILE%\sub */
static int homedir(const WCHAR *env, const WCHAR *sub, WCHAR *out)
{
	DWORD n = GetEnvironmentVariableW(env, out, MAX_PATH);
	if (n && n < MAX_PATH) return 1;
	n = GetEnvironmentVariableW(L"USERPROFILE", out, MAX_PATH);
	if (!n || n + wcslen(sub) + 2 >= MAX_PATH) return 0;
	wcscat(out, L"\\");
	wcscat(out, sub);
	return 1;
}

static const WCHAR *basename_w(const WCHAR *path)
{
	const WCHAR *b = wcsrchr(path, L'\\');
	return b && b[1] ? b + 1 : path;
}

/* the git dir for the work tree at d (".git" folder, or the folder a worktree's ".git" file names) */
static int find_gitdir(const WCHAR *d, WCHAR *gd)
{
	WCHAR p[MAX_PATH];
	_snwprintf(p, MAX_PATH, L"%ls\\.git", d);
	p[MAX_PATH - 1] = 0;
	DWORD a = GetFileAttributesW(p);
	if (a == INVALID_FILE_ATTRIBUTES) return 0;
	if (a & FILE_ATTRIBUTE_DIRECTORY) { wcscpy(gd, p); return 1; }
	char *t = slurp(p, 4096, NULL), g[MAX_PATH];
	gd[0] = 0;
	if (t && side_gitdir(t, g, sizeof g)) {
		WCHAR w[MAX_PATH];
		u2w(g, w, MAX_PATH);
		if (w[0] && (w[1] == L':' || w[0] == L'\\' || w[0] == L'/')) wcscpy(gd, w);
		else { _snwprintf(gd, MAX_PATH, L"%ls\\%ls", d, w); gd[MAX_PATH - 1] = 0; }
		for (WCHAR *c = gd; *c; c++) if (*c == L'/') *c = L'\\';
	}
	free(t);
	return 1; /* a repository even if the file could not be read */
}

static void load_repo(void)
{
	WCHAR d[MAX_PATH], gd[MAX_PATH];
	wcscpy(d, side.dir);
	side.branch[0] = side.gitdir[0] = side.common[0] = 0;
	for (;;) {
		if (find_gitdir(d, gd)) {
			wcscpy(side.repo, basename_w(d));
			wcscpy(side.gitdir, gd);
			wcscpy(side.common, gd);
			/* <main>\.git\worktrees\<name>: show the main repository's name */
			WCHAR *wt = wcsstr(gd, L"\\.git\\worktrees\\");
			if (wt) {
				WCHAR m[MAX_PATH];
				wcsncpy(m, gd, wt - gd);
				m[wt - gd] = 0;
				wcscpy(side.repo, basename_w(m));
				_snwprintf(side.common, MAX_PATH, L"%ls\\.git", m);
				side.common[MAX_PATH - 1] = 0;
			}
			if (gd[0]) {
				WCHAR p[MAX_PATH];
				char *h, b[256];
				_snwprintf(p, MAX_PATH, L"%ls\\HEAD", gd);
				p[MAX_PATH - 1] = 0;
				if ((h = slurp(p, 4096, NULL)) && side_git_branch(h, b, sizeof b)) u2w(b, side.branch, 256);
				free(h);
			}
			return;
		}
		WCHAR *up = wcsrchr(d, L'\\');
		if (!up || !up[1]) break;                     /* reached a root such as C:\ */
		if (up == d + 2 && d[1] == L':') up[1] = 0;   /* C:\x -> C:\ */
		else *up = 0;
	}
	wcscpy(side.repo, basename_w(side.dir)); /* not a repository: the folder name */
}

/* the `max` newest entries of dir matching pat: folders by name (YYYY, MM, DD), files by time */
static int listdir(const WCHAR *dir, const WCHAR *pat, int dirs, WCHAR (*out)[128], long long *mt, int max)
{
	WCHAR q[MAX_PATH];
	WIN32_FIND_DATAW fd;
	long long tbuf[16];
	int n = 0;
	if (!mt) mt = tbuf;
	_snwprintf(q, MAX_PATH, L"%ls\\%ls", dir, pat);
	q[MAX_PATH - 1] = 0;
	HANDLE h = FindFirstFileW(q, &fd);
	if (h == INVALID_HANDLE_VALUE) return 0;
	do {
		int isdir = !!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
		if (fd.cFileName[0] == L'.' || isdir != dirs || wcslen(fd.cFileName) >= 128) continue;
		long long t = dirs ? 0 : ft2unix(fd.ftLastWriteTime);
		int i = n;
		if (n == max) { /* full: replace the oldest if this one is newer */
			i = 0;
			for (int k = 1; k < max; k++)
				if (dirs ? wcscmp(out[k], out[i]) < 0 : mt[k] < mt[i]) i = k;
			if (dirs ? wcscmp(fd.cFileName, out[i]) <= 0 : t <= mt[i]) continue;
		} else {
			n++;
		}
		wcscpy(out[i], fd.cFileName);
		mt[i] = t;
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	for (int a = 1; a < n; a++) /* newest first */
		for (int b = a; b > 0 && (dirs ? wcscmp(out[b], out[b - 1]) > 0 : mt[b] > mt[b - 1]); b--) {
			WCHAR tw[128];
			long long tt = mt[b];
			wcscpy(tw, out[b]); wcscpy(out[b], out[b - 1]); wcscpy(out[b - 1], tw);
			mt[b] = mt[b - 1]; mt[b - 1] = tt;
		}
	return n;
}

/* the newest Codex session log that carries rate_limits: sessions\YYYY\MM\DD\*.jsonl */
static void load_codex(void)
{
	WCHAR root[MAX_PATH], yp[MAX_PATH], mp[MAX_PATH], dp[MAX_PATH], fp[MAX_PATH];
	WCHAR y[2][128], m[2][128], d[4][128], f[6][128];
	long long mt[6];
	int tries = 0;
	side.hcodex = 0;
	if (!homedir(L"CODEX_HOME", L".codex", root) || wcslen(root) > MAX_PATH - 64) return;
	wcscat(root, L"\\sessions");
	int ny = listdir(root, L"*", 1, y, NULL, 2);
	for (int iy = 0; iy < ny; iy++) {
		_snwprintf(yp, MAX_PATH, L"%ls\\%ls", root, y[iy]);
		int nm = listdir(yp, L"*", 1, m, NULL, 2);
		for (int im = 0; im < nm; im++) {
			_snwprintf(mp, MAX_PATH, L"%ls\\%ls", yp, m[im]);
			int nd = listdir(mp, L"*", 1, d, NULL, 4);
			for (int id = 0; id < nd; id++) {
				_snwprintf(dp, MAX_PATH, L"%ls\\%ls", mp, d[id]);
				int nf = listdir(dp, L"*.jsonl", 0, f, mt, 6);
				for (int i = 0; i < nf; i++) {
					if (++tries > 12) return;
					_snwprintf(fp, MAX_PATH, L"%ls\\%ls", dp, f[i]);
					fp[MAX_PATH - 1] = 0;
					char *t = slurp(fp, 1024 * 1024, NULL);
					int ok = t && side_codex_usage(t, &side.codex);
					free(t);
					if (ok) { side.hcodex = 1; return; }
				}
			}
		}
	}
}

static void load_side(void)
{
	WCHAR p[MAX_PATH];
	load_repo();
	side.hclaude = 0;
	if (homedir(L"CLAUDE_CONFIG_DIR", L".claude", p) && wcslen(p) < MAX_PATH - 30) {
		wcscat(p, L"\\statusline-last.json");
		char *t = slurp(p, 1024 * 1024, &side.claude_at);
		side.hclaude = t && side_claude_usage(t, &side.claude) > 0;
		free(t);
	}
	load_codex();
}

static void sidetext(const WCHAR *s, int x, int y, int w, int h, HFONT f, uint32_t col, UINT fl)
{
	RECT r = { x, y, x + w, y + h };
	SelectObject(memdc, f);
	SetTextColor(memdc, cref(col));
	DrawTextW(memdc, s, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | fl);
}

/* "戻り 14:05" today, "戻り 12/3 10:00" on another day */
static void fmtreset(long long t, WCHAR *out, int n)
{
	time_t now = time(NULL), tt = (time_t)t;
	struct tm a, *b;
	b = localtime(&now);
	if (!b) { out[0] = 0; return; }
	a = *b;
	if (!(b = localtime(&tt))) { out[0] = 0; return; }
	if (a.tm_year == b->tm_year && a.tm_yday == b->tm_yday) _snwprintf(out, n, L"戻り %02d:%02d", b->tm_hour, b->tm_min);
	else _snwprintf(out, n, L"戻り %d/%d %02d:%02d", b->tm_mon + 1, b->tm_mday, b->tm_hour, b->tm_min);
	out[n - 1] = 0;
}

/* one AI: name, then a bar per window. Returns the y below it */
static int drawusage(const WCHAR *name, int have, const Usage *u, long long at, int x, int y, int w)
{
	int lh = MulDiv(18, dpi, 96), bh = MulDiv(5, dpi, 96), gap = MulDiv(6, dpi, 96);
	long long now = (long long)time(NULL);
	sidetext(name, x, y, w, lh, uibold, cfg.fg, DT_LEFT);
	if (have && at > 0 && now - at > 10 * 60) { /* the CLI has not written it for a while */
		WCHAR ago[32];
		long long mins = (now - at) / 60;
		if (mins < 120) _snwprintf(ago, 32, L"%lld分前の値", mins);
		else if (mins < 48 * 60) _snwprintf(ago, 32, L"%lld時間前の値", mins / 60);
		else _snwprintf(ago, 32, L"%lld日前の値", mins / 1440);
		ago[31] = 0;
		sidetext(ago, x, y, w, lh, uifont, cfg.c[8], DT_RIGHT);
	}
	y += lh + gap / 2;
	if (!have) { sidetext(L"—", x, y, w, lh, uifont, cfg.c[8], DT_LEFT); return y + lh + gap; }
	for (int i = 0; i < 2; i++) {
		const Limit *l = &u->l[i];
		if (!l->ok) continue;
		int done = l->resets > 0 && now >= l->resets; /* the window has rolled over since */
		double pct = done ? 0 : l->pct;
		char lb[32];
		WCHAR wl[32], pc[16], rs[48];
		side_window_label(l->minutes, lb, sizeof lb);
		u2w(lb, wl, 32);
		_snwprintf(pc, 16, L"%.0f%%", pct);
		pc[15] = 0;
		uint32_t col = pct < 70 ? cfg.c[2] : pct < 90 ? cfg.c[3] : cfg.c[1];
		sidetext(wl, x, y, w, lh, uifont, cfg.c[8], DT_LEFT);
		sidetext(pc, x, y, w, lh, uifont, done ? cfg.c[8] : col, DT_RIGHT);
		y += lh;
		fillrect(x, y, w, bh, mix(cfg.c[8], cfg.bar, 30));
		int fw = (int)(w * pct / 100 + 0.5);
		if (fw > 0) fillrect(x, y, fw, bh, col);
		y += bh;
		if (done) wcscpy(rs, L"戻り済み");
		else if (l->resets > 0) fmtreset(l->resets, rs, 48);
		else rs[0] = 0;
		if (rs[0]) { sidetext(rs, x, y, w, lh, uifont, cfg.c[8], DT_LEFT); y += lh; }
		y += gap;
	}
	return y + gap;
}

/* ---------- the agents (係) of the followed AI session: a tree in the left column under the usage ---------- */

#define MAXAG 48
typedef struct {
	char id[100], kind[48], desc[120], thread[48]; /* thread: a Codex child's thread id */
	long long start, end;                          /* unix seconds; end = 0 while it runs */
	int state;                                     /* 0 running, 1 done, 2 failed */
} Agent;
static struct { Agent a[MAXAG]; int n, who, phase; } ag; /* who: 1 Claude, 2 Codex (whose log the AI memo follows), 0 none */

static void aa_disc(float cx, float cy, float r, float ri, uint32_t rgb, RECT clip);

static void fmtelapsed(long long s, WCHAR *out, int n)
{
	if (s < 0) s = 0;
	if (s < 60) _snwprintf(out, n, L"%llds", s);
	else if (s < 3600) _snwprintf(out, n, L"%lldm", s / 60);
	else _snwprintf(out, n, L"%lldh%lldm", s / 3600, s % 3600 / 60);
	out[n - 1] = 0;
}

static int ag_running(void)
{
	int k = 0;
	for (int i = 0; i < ag.n; i++) k += ag.a[i].state == 0;
	return k;
}

/* the root (Claude / Codex) and one line per agent: ● running (yellow, pulsing), a green check when done, a red cross when
 * it failed. The newest agents stay when the room is short */
static void drawagents(int x, int y, int w, int ybot)
{
	int lh = MulDiv(18, dpi, 96), g = MulDiv(12, dpi, 96), r4 = MulDiv(4, dpi, 96);
	if (!ag.who || ybot - y < lh * 3) return;
	uint32_t muted = mix(cfg.fg, cfg.bar, 68), line = mix(cfg.c[8], cfg.bar, 60);
	long long now = (long long)time(NULL);
	WCHAR t[64];
	RECT clip = { x, y, x + w, ybot };
	sidetext(L"係", x, y, w, lh, uifont, mix(cfg.fg, cfg.bar, 55), DT_LEFT);
	y += lh + g / 3;
	int run = ag_running();
	sidetext(ag.who == 1 ? L"Claude" : L"Codex", x, y, w, lh, uibold, cfg.fg, DT_LEFT);
	if (ag.n) {
		_snwprintf(t, 64, run ? L"%d 動いている" : L"%d 件", run ? run : ag.n);
		t[63] = 0;
		sidetext(t, x, y, w, lh, uifont, run ? cfg.c[3] : muted, DT_RIGHT);
	}
	y += lh;
	int cap = (ybot - y) / lh, first = 0, hidden = 0;
	if (ag.n == 0) {
		sidetext(L"まだありません", x + lh, y, w - lh, lh, uifont, muted, DT_LEFT);
		return;
	}
	if (cap < 1) return;
	if (ag.n > cap) { int shown = cap > 1 ? cap - 1 : 0; first = ag.n - shown; hidden = first; }
	int rows = ag.n - first + (hidden ? 1 : 0), row = 0;
	int cx = x + lh / 2 - MulDiv(2, dpi, 96), stub = MulDiv(8, dpi, 96);
	if (hidden) {
		fillrect(cx, y, 1, lh / 2 + 1, line);
		_snwprintf(t, 64, L"… 古い %d 件", hidden);
		t[63] = 0;
		sidetext(t, cx + stub + MulDiv(6, dpi, 96), y, w - lh, lh, uifont, muted, DT_LEFT);
		row++;
	}
	for (int i = first; i < ag.n; i++, row++) {
		const Agent *a = &ag.a[i];
		int top = y + row * lh, mid = top + lh / 2, last = row == rows - 1;
		fillrect(cx, top, 1, last ? lh / 2 + 1 : lh, line);
		fillrect(cx, mid, stub, 1, line);
		int ix = cx + stub + MulDiv(7, dpi, 96);
		uint32_t col = a->state == 0 ? (ag.phase ? cfg.c[3] : mix(cfg.c[3], cfg.bar, 45)) : a->state == 1 ? cfg.c[2] : cfg.c[1];
		if (a->state == 0) {
			GdiFlush();
			aa_disc((float)ix, (float)mid, (float)r4 - .5f, 0.f, col, clip);
		} else {
			HPEN pen = CreatePen(PS_SOLID, MulDiv(2, dpi, 96) > 1 ? MulDiv(2, dpi, 96) : 1, cref(col));
			HGDIOBJ op = SelectObject(memdc, pen);
			int s = r4 - 1;
			if (a->state == 1) { /* a check */
				MoveToEx(memdc, ix - s, mid, NULL); LineTo(memdc, ix - s / 3, mid + s); LineTo(memdc, ix + s + 1, mid - s);
			} else { /* a cross */
				MoveToEx(memdc, ix - s, mid - s, NULL); LineTo(memdc, ix + s + 1, mid + s + 1);
				MoveToEx(memdc, ix + s, mid - s, NULL); LineTo(memdc, ix - s - 1, mid + s + 1);
			}
			SelectObject(memdc, op);
			DeleteObject(pen);
		}
		/* the elapsed time on the right, the kind in bold, then the description */
		WCHAR el[24], kd[48], ds[120];
		fmtelapsed((a->end ? a->end : now) - a->start, el, 24);
		SIZE se, sk;
		SelectObject(memdc, uifont);
		GetTextExtentPoint32W(memdc, el, (int)wcslen(el), &se);
		sidetext(el, x, top, w, lh, uifont, muted, DT_RIGHT);
		u2w(a->kind[0] ? a->kind : "agent", kd, 48);
		SelectObject(memdc, uibold);
		GetTextExtentPoint32W(memdc, kd, (int)wcslen(kd), &sk);
		int tx = ix + r4 + MulDiv(6, dpi, 96), room = x + w - (int)se.cx - MulDiv(8, dpi, 96) - tx;
		if (room < 8) continue;
		if (sk.cx > room) sk.cx = room;
		sidetext(kd, tx, top, (int)sk.cx, lh, uibold, a->state == 2 ? cfg.c[1] : cfg.fg, DT_LEFT);
		u2w(a->desc, ds, 120);
		if (ds[0] && room - (int)sk.cx > MulDiv(24, dpi, 96))
			sidetext(ds, tx + (int)sk.cx + MulDiv(8, dpi, 96), top, room - (int)sk.cx - MulDiv(8, dpi, 96), lh, uifont, muted, DT_LEFT);
	}
}

static RECT newbtn; /* the "new nterm" button in the left column; empty when not drawn */

static void drawleft(int w)
{
	SetRectEmpty(&newbtn);
	if (w <= 0) return;
	int g = MulDiv(12, dpi, 96), x = g, iw = w - 2 * g, y = g, lh = MulDiv(18, dpi, 96), th = MulDiv(24, dpi, 96);
	fillrect(0, 0, w, wh, cfg.bar);
	if (iw < MulDiv(24, dpi, 96)) return; /* too narrow to say anything */
	SetTextAlign(memdc, TA_LEFT | TA_TOP);
	sidetext(side.repo, x, y, iw, th, uibold, cfg.fg, DT_LEFT);
	y += th;
	if (side.branch[0]) { sidetext(side.branch, x, y, iw, lh, uifont, cfg.c[6], DT_LEFT); y += lh; }
	y += g;
	fillrect(x, y, iw, 1, mix(cfg.c[8], cfg.bar, 35));
	y += g;
	sidetext(L"使用量", x, y, iw, lh, uifont, cfg.c[8], DT_LEFT);
	y += lh + g / 2;
	y = drawusage(L"Claude", side.hclaude, &side.claude, side.claude_at, x, y, iw);
	y = drawusage(L"Codex", side.hcodex, &side.codex, 0, x, y, iw);
	/* bottom left: open another nterm in this folder. Hidden when the usage would be covered */
	int bh = MulDiv(30, dpi, 96), by = wh - g - bh;
	if (ag.who && by - g > y + lh * 3) { /* the agents fill what is left between the usage and the button */
		fillrect(x, y, iw, 1, mix(cfg.c[8], cfg.bar, 35));
		drawagents(x, y + g, iw, by - g);
	}
	if (by >= y) {
		SetRect(&newbtn, x, by, x + iw, by + bh);
		fillrect(x, by, iw, bh, mix(cfg.c[8], cfg.bar, 22));
		fillrect(x, by, iw, 1, mix(cfg.c[8], cfg.bar, 40));
		sidetext(L"＋ 新しい nterm", x, by, iw, bh, uifont, cfg.fg, DT_CENTER);
	} else {
		SetRectEmpty(&newbtn);
	}
	SetTextAlign(memdc, TA_LEFT | TA_BASELINE);
}

static int divw(void) { return MulDiv(1, dpi, 96) ? MulDiv(1, dpi, 96) : 1; }

/* ---------- right column ---------- */

static const WCHAR *const rtabname[3] = { L"端末", L"AIメモ", L"グラフ" };
static int gdiff_open; /* the graph tab shows a file's diff under the table (see the graph tab below) */

static int visible(const Pane *p)
{
	if (!p) return 0;
	if (p == mainp) return !edp; /* the editor covers the main column */
	if (p == edp) return 1;
	return rvis && ((p == rtermp && rtab == 0) || ((p == thinkp || p == toolp) && rtab == 1) ||
	               (p == diffp && rtab == 2 && gdiff_open));
}

/* the right column's x (after the divider) */
static int rightx(void) { return mx + mw + divw(); }

/* which tab is at (px, py), or -1 */
static int tabat(int px, int py)
{
	int x0 = rightx(), w = ww - x0;
	if (!rvis || py < 0 || py >= tbh || px < x0 || w <= 0) return -1;
	return clampi((px - x0) * 3 / w, 0, 2);
}

static void drawtabs(int x0, int w)
{
	int acc = MulDiv(2, dpi, 96);
	/* a strip that is not exactly the bar or background color is never made see-through by glass, and the labels
	 * of the tabs that are not selected are bright enough to read over a light desktop */
	uint32_t strip = mix(cfg.fg, cfg.bar, 8);
	fillrect(x0, 0, w, tbh, strip);
	SetTextAlign(memdc, TA_LEFT | TA_TOP);
	for (int i = 0; i < 3; i++) {
		int x = x0 + w * i / 3, tw = x0 + w * (i + 1) / 3 - x;
		if (i == rtab) {
			fillrect(x, 0, tw, tbh, cfg.bg);
			fillrect(x, 0, tw, acc, cfg.cursor); /* accent line */
		}
		sidetext(rtabname[i], x, 0, tw, tbh, uifont, i == rtab ? cfg.fg : mix(cfg.fg, strip, 72), DT_CENTER);
	}
	SetTextAlign(memdc, TA_LEFT | TA_BASELINE);
}

/* the session log the AI memo follows */
static struct {
	WCHAR path[MAX_PATH];
	int who;             /* 0 none, 1 Claude Code, 2 Codex */
	long long off;       /* bytes read so far */
	long long mtime;     /* when the log was last written, unix seconds */
	MemoState st;
	char *part;          /* an incomplete last line */
	size_t plen;
	int skip;            /* drop up to the first newline (we started in the middle of a line) */
	int any;             /* something is in the thoughts pane */
} memo;

static void drawframe(Pane *p);

static void memohead(int x, int y, int w, int h, const WCHAR *title, const WCHAR *right)
{
	int g = MulDiv(10, dpi, 96);
	if (h <= 0) return;
	fillrect(x, y, w, h, cfg.bar);
	sidetext(title, x + g, y, w - 2 * g, h, uifont, cfg.fg, DT_LEFT);
	if (right && right[0]) sidetext(right, x + g, y, w - 2 * g, h, uifont, cfg.c[8], DT_RIGHT);
}

static void drawmemo(int x, int y, int w, int h)
{
	WCHAR src[64];
	(void)h;
	if (!memo.who) {
		wcscpy(src, L"記録なし");
	} else {
		const WCHAR *name = memo.who == 1 ? L"Claude" : L"Codex";
		long long ago = ((long long)time(NULL) - memo.mtime) / 60;
		if (ago < 1) _snwprintf(src, 64, L"%ls", name);
		else if (ago < 120) _snwprintf(src, 64, L"%ls · %lld分前", name, ago);
		else _snwprintf(src, 64, L"%ls · %lld時間前", name, ago / 60);
		src[63] = 0;
	}
	SetTextAlign(memdc, TA_LEFT | TA_TOP);
	memohead(x, y, w, thinkp->y - y, L"考え", src);
	memohead(x, thinkp->y + thinkp->h, w, toolp->y - (thinkp->y + thinkp->h), L"ツール", L"");
	SetTextAlign(memdc, TA_LEFT | TA_BASELINE);
	drawframe(thinkp);
	drawframe(toolp);
}

/* the parts of a pane that rows do not cover: top padding and below the last row */
static void drawframe(Pane *p)
{
	int gb = p->y + pad + p->t->rows * pface(p)->ch;
	fillbg(p->x, p->y, p->w, pad);
	if (gb < p->y + p->h) fillbg(p->x, gb, p->w, p->y + p->h - gb);
	term_dirty_all(p->t);
	p->lastcy = -1;
}

/* ---------- the commit graph tab: a table like VS Code's Git Graph (mhutchie.git-graph) ---------- */

/* Columns: Graph | Description | Date | Author | Commit. The commits come from `git log --all` (graph_thread below), the
 * lanes from side_graph_layout (side.c). Lines and dots are blended into the pixels by hand so that curves are smooth.
 * Clicking a row opens a "commit details" band right under it (the rows below move down): the message on one side,
 * the changed files as a tree on the other. Clicking a file opens its diff in diffp, a terminal without a process,
 * in the lower part of the tab. The first row is "Uncommitted Changes (N)" when the work tree has changes. */

typedef struct { char st, untracked; int add, del; char path[300]; } GFile;       /* st: A M D R (C T U are shown as M) */
typedef struct { int depth, fi; WCHAR name[160]; } GTree;              /* a line of the file tree; fi < 0: a folder */

static GitCommit *gcm;    /* the commits, newest first (heap) */
static GraphRow *grw;     /* their lanes (heap) */
static int gn, gcols;     /* rows, and the widest lane count */
static GFile *gunf;       /* the changed files of the work tree (git status) */
static int gunc;          /* how many; 0: no "Uncommitted Changes" row */
static WCHAR gmsg[400];   /* what to say instead of a table (not a repository, no commits, git missing) */
static char gsel[72];     /* the open commit ("*": the uncommitted row); kept when the list is read again */
static int gscroll;       /* pixels the rows are scrolled */
static int ghover = -1;   /* the row under the mouse */
static int gfocus;        /* the last click was in the graph: Esc closes the band / the diff */
static int gdiff_open;    /* the diff area is shown below the table */
static char gdiff_path[300];
static RECT grect, ghead; /* the table (header row included) and the diff's heading (client coordinates) */
static struct {           /* the details of the open commit */
	char hash[72];
	int ok;               /* loaded */
	WCHAR *info;          /* "Commit: ...\nParents: ..." */
	GFile *f; int nf;
	GTree *t; int nt, tcap;
} gdet;

static int growh(void) { int a = MulDiv(24, dpi, 96); return face[1].ch > a ? face[1].ch : a; }
static int gcolw(void) { return MulDiv(16, dpi, 96); }
static int gnrows(void) { return gn + (gunc > 0); }

/* the row (0 = uncommitted when there is one) of the open commit, or -1 */
static int gselrow(void)
{
	if (!gsel[0]) return -1;
	if (gsel[0] == '*') return gunc > 0 ? 0 : -1;
	for (int i = 0; i < gn; i++)
		if (!strcmp(gcm[i].hash, gsel)) return i + (gunc > 0);
	return -1;
}

/* Git Graph's default lane colors */
static uint32_t lanecolor(int i)
{
	static const uint32_t gg[12] = { 0x0085d9, 0xd9008f, 0x00d90a, 0xd98500, 0xa300d9, 0xff0000,
	                                 0x00d9cc, 0xe138e8, 0x85d900, 0xdc5b23, 0x6f24d6, 0xffcc00 };
	return gg[(i % 12 + 12) % 12];
}

/* blend rgb into the pixel at (x, y) by cov (0..1), inside clip */
static void aa_put(int x, int y, uint32_t rgb, float cov, const RECT *c)
{
	if (cov <= 0.f || x < c->left || x >= c->right || y < c->top || y >= c->bottom) return;
	uint32_t *d = &pix[(size_t)y * ww + x], o = 0;
	int a = (int)(cov * 256.f + 0.5f);
	if (a > 256) a = 256;
	for (int s = 0; s <= 16; s += 8) {
		int dc = (int)(*d >> s & 255), sc = (int)(rgb >> s & 255);
		o |= (uint32_t)((dc * (256 - a) + sc * a) >> 8) << s;
	}
	*d = o;
}

static RECT clipto(RECT c, int l, int t, int r, int b)
{
	if (c.left < l) c.left = l;
	if (c.top < t) c.top = t;
	if (c.right > r) c.right = r;
	if (c.bottom > b) c.bottom = b;
	if (c.left < 0) c.left = 0;
	if (c.top < 0) c.top = 0;
	if (c.right > ww) c.right = ww;
	if (c.bottom > wh) c.bottom = wh;
	return c;
}

static float segdist(float px, float py, float ax, float ay, float bx, float by)
{
	float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay, l2 = vx * vx + vy * vy;
	float t = l2 > 0.f ? (wx * vx + wy * vy) / l2 : 0.f;
	if (t < 0.f) t = 0.f;
	if (t > 1.f) t = 1.f;
	float dx = wx - t * vx, dy = wy - t * vy;
	return sqrtf(dx * dx + dy * dy);
}

/* a line of half width hw along the points pt[0..n) (x, y pairs), cut flat at clip's top and bottom so that the
 * pieces of one lane in consecutive rows meet without a seam */
static void aa_path(const float *pt, int n, float hw, uint32_t rgb, RECT clip)
{
	float x0 = pt[0], x1 = pt[0];
	for (int i = 1; i < n; i++) {
		if (pt[2 * i] < x0) x0 = pt[2 * i];
		if (pt[2 * i] > x1) x1 = pt[2 * i];
	}
	RECT c = clipto(clip, (int)floorf(x0 - hw - 1.f), clip.top, (int)ceilf(x1 + hw + 1.f), clip.bottom);
	for (int y = c.top; y < c.bottom; y++)
		for (int x = c.left; x < c.right; x++) {
			float px = (float)x + .5f, py = (float)y + .5f, best = 1e9f;
			for (int k = 0; k + 1 < n; k++) {
				float d = segdist(px, py, pt[2 * k], pt[2 * k + 1], pt[2 * k + 2], pt[2 * k + 3]);
				if (d < best) best = d;
			}
			aa_put(x, y, rgb, hw + .5f - best, &c);
		}
}

/* a filled dot, or a ring when ri > 0 */
static void aa_disc(float cx, float cy, float r, float ri, uint32_t rgb, RECT clip)
{
	RECT c = clipto(clip, (int)floorf(cx - r - 1.f), (int)floorf(cy - r - 1.f), (int)ceilf(cx + r + 1.f), (int)ceilf(cy + r + 1.f));
	for (int y = c.top; y < c.bottom; y++)
		for (int x = c.left; x < c.right; x++) {
			float dx = (float)x + .5f - cx, dy = (float)y + .5f - cy, d = sqrtf(dx * dx + dy * dy), cov = r + .5f - d;
			if (ri > 0.f && d - ri + .5f < cov) cov = d - ri + .5f;
			aa_put(x, y, rgb, cov, &c);
		}
}

/* one lane line from (xa, ya) to (xb, yb) (ya < yb): straight, or Git Graph's "rounded" Bezier with vertical
 * tangents at both ends when it changes column. It stops flat at the rows ya..yb */
static void lane_line(float xa, float ya, float xb, float yb, uint32_t rgb, float hw, RECT clip)
{
	float pt[2 * 17];
	int n = 2;
	pt[0] = xa; pt[1] = ya;
	if (xa == xb) {
		pt[2] = xb; pt[3] = yb;
	} else {
		float d = (yb - ya) * 0.8f;
		n = 17;
		for (int i = 0; i < 17; i++) { /* cubic Bezier: (xa, ya) (xa, ya + d) (xb, yb - d) (xb, yb) */
			float t = (float)i / 16.f, u = 1.f - t;
			pt[2 * i] = u * u * u * xa + 3.f * u * u * t * xa + 3.f * u * t * t * xb + t * t * t * xb;
			pt[2 * i + 1] = u * u * u * ya + 3.f * u * u * t * (ya + d) + 3.f * u * t * t * (yb - d) + t * t * t * yb;
			if (pt[2 * i + 1] < ya) pt[2 * i + 1] = ya;
			if (pt[2 * i + 1] > yb) pt[2 * i + 1] = yb;
		}
	}
	aa_path(pt, n, hw, rgb, clipto(clip, clip.left, (int)ya, clip.right, (int)yb));
}

/* ---- layout of the table ---- */

typedef struct {
	int x, y, w, h;                    /* the table */
	int lanel, laner, tx, tr;          /* lanes' left / right, text area's left / right */
	int xdesc, descw, xdate, wdate, xauth, wauth, xcom, wcom; /* columns (w = 0: hidden) */
} GLay;

static void glay(GLay *L)
{
	int g = MulDiv(8, dpi, 96), sbw = MulDiv(4, dpi, 96);
	int w = grect.right - grect.left, lanes = gcols, m = gcolw() ? (w * 38 / 100) / gcolw() : 1;
	if (lanes > m) lanes = m;
	if (lanes < 1) lanes = 1;
	if (lanes < 3 && m >= 3) lanes = 3; /* room for the "Graph" heading */
	L->x = grect.left; L->y = grect.top; L->w = w; L->h = grect.bottom - grect.top;
	L->lanel = L->x + g;
	L->laner = L->lanel + lanes * gcolw();
	L->tx = L->laner + g;
	L->tr = L->x + w - g - sbw;
	int avail = L->tr - L->tx, mind = MulDiv(170, dpi, 96);
	int wd = MulDiv(118, dpi, 96), wa = MulDiv(100, dpi, 96), wc = MulDiv(66, dpi, 96);
	/* hide Date first, then Author, then Commit, when the description would get too narrow */
	int sd = 1, sa = 1, sc = 1;
	if (avail - (wd + wa + wc) < mind) sd = 0;
	if (avail - (sd * wd + wa + wc) < mind) sa = 0;
	if (avail - (sd * wd + sa * wa + wc) < mind) sc = 0;
	L->wcom = sc ? wc : 0; L->wauth = sa ? wa : 0; L->wdate = sd ? wd : 0;
	L->descw = avail - L->wcom - L->wauth - L->wdate;
	L->xdesc = L->tx;
	L->xdate = L->xdesc + L->descw;
	L->xauth = L->xdate + L->wdate;
	L->xcom = L->xauth + L->wauth;
}

static const WCHAR *gband_text(void) { return gdet.ok && gdet.info ? gdet.info : L"読み込み中…"; }

typedef struct { int x, y, w, h, lx, ly, lw, lh, tx, ty, tw, th, linh; } GBand;

/* the band under a row: where the text and the file tree go (by = the band's top) */
static void band_rects(const GLay *L, int by, GBand *b)
{
	int pd = MulDiv(10, dpi, 96), bx = L->tx - MulDiv(2, dpi, 96), bw = L->tr - bx + MulDiv(4, dpi, 96);
	int side = bw >= MulDiv(560, dpi, 96); /* wide enough for the text and the tree side by side */
	b->linh = MulDiv(20, dpi, 96);
	b->x = bx; b->y = by; b->w = bw;
	b->lx = bx + pd; b->ly = by + pd;
	b->lw = (side ? bw / 2 : bw) - 2 * pd;
	RECT r = { 0, 0, b->lw > 10 ? b->lw : 10, 0 };
	HGDIOBJ old = memdc ? SelectObject(memdc, uifont) : NULL;
	b->lh = b->linh * 3;
	if (memdc && DrawTextW(memdc, gband_text(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX)) b->lh = r.bottom + MulDiv(2, dpi, 96);
	if (old) SelectObject(memdc, old);
	b->th = gdet.ok ? gdet.nt * b->linh : 0;
	if (side) {
		b->tx = bx + bw / 2 + pd / 2; b->ty = by + pd; b->tw = bw / 2 - pd - pd / 2;
		b->h = pd * 2 + (b->lh > b->th ? b->lh : b->th);
	} else {
		b->tx = bx + pd; b->ty = by + pd + b->lh + (b->th ? pd : 0); b->tw = bw - 2 * pd;
		b->h = pd * 2 + b->lh + (b->th ? pd + b->th : 0);
	}
}

static int gbandh(const GLay *L)
{
	GBand b;
	band_rects(L, 0, &b);
	return b.h;
}

/* y of row k's top within the rows area (the band under the open row pushes the later rows down) */
static int growtop(int k, int ke, int hb) { return k * growh() + (ke >= 0 && k > ke ? hb : 0); }

static int gcontent_h(const GLay *L)
{
	int ke = gselrow();
	return gnrows() * growh() + (ke >= 0 ? gbandh(L) : 0);
}

static void graph_clamp(void)
{
	GLay L;
	glay(&L);
	int max = gcontent_h(&L) - (L.h - growh());
	if (max < 0) max = 0;
	gscroll = clampi(gscroll, 0, max);
}

/* ---- ref labels: the lane color's frame, an icon cell, the name; a local branch also shows its "origin" ---- */

static void gicon(int kind, int x, int y, int s, uint32_t col)
{
	int u = s / 8 > 0 ? s / 8 : 1, cx = x + s / 2, cy = y + s / 2;
	HPEN pen = CreatePen(PS_SOLID, u > 1 ? u : 1, cref(col));
	HGDIOBJ op = SelectObject(memdc, pen), ob = SelectObject(memdc, GetStockObject(NULL_BRUSH));
	if (kind == REF_TAG) { /* a luggage tag */
		POINT p[5] = { { cx - 3 * u, cy - 3 * u }, { cx + 1 * u, cy - 3 * u }, { cx + 4 * u, cy }, { cx + 1 * u, cy + 3 * u }, { cx - 3 * u, cy + 3 * u } };
		Polygon(memdc, p, 5);
		Ellipse(memdc, cx - 2 * u, cy - u, cx - u + 1, cy);
	} else { /* a branch: two dots on a line, and one beside it joined by a short line */
		MoveToEx(memdc, cx - 2 * u, cy - 3 * u, NULL); LineTo(memdc, cx - 2 * u, cy + 3 * u);
		MoveToEx(memdc, cx + 2 * u, cy - 2 * u, NULL); LineTo(memdc, cx + 2 * u, cy - u); LineTo(memdc, cx - 2 * u, cy + u);
		Ellipse(memdc, cx - 3 * u, cy - 4 * u, cx - u + 1, cy - 2 * u);
		Ellipse(memdc, cx - 3 * u, cy + 2 * u, cx - u + 1, cy + 4 * u);
		Ellipse(memdc, cx + u, cy - 3 * u, cx + 3 * u + 1, cy - u);
	}
	SelectObject(memdc, ob);
	SelectObject(memdc, op);
	DeleteObject(pen);
}

typedef struct { const char *name; const char *remote; int kind, bold; } GRef;

/* the labels of one commit, merged the way Git Graph does it. Returns how many */
static int grefs(const GitCommit *c, GRef *out, int max)
{
	int used[GRAPH_MAXREF] = { 0 }, n = 0;
	for (int pass = 0; pass < 3; pass++)
		for (int k = 0; k < c->nref && n < max; k++) {
			int kind = c->ref[k].kind;
			const char *nm = c->ref[k].name;
			if (used[k]) continue;
			if (pass == 0 && kind != REF_HEAD) continue;
			if (pass == 1 && kind != REF_LOCAL) continue;
			if (pass == 2 && kind != REF_REMOTE && kind != REF_TAG) continue;
			used[k] = 1;
			if (kind == REF_REMOTE) { /* origin/HEAD is not shown */
				size_t l = strlen(nm);
				if (l > 5 && !strcmp(nm + l - 5, "/HEAD")) continue;
			}
			out[n].name = nm; out[n].remote = NULL;
			out[n].kind = kind == REF_TAG ? REF_TAG : kind == REF_REMOTE ? REF_REMOTE : REF_LOCAL;
			out[n].bold = kind == REF_HEAD;
			if (kind == REF_HEAD || kind == REF_LOCAL) {
				for (int j = 0; j < c->nref; j++) { /* the same branch on a remote */
					const char *rn = c->ref[j].name;
					if (c->ref[j].kind != REF_REMOTE || used[j]) continue;
					const char *sl = strchr(rn, '/');
					if (sl && !strcmp(sl + 1, nm)) { out[n].remote = rn; used[j] = 1; break; }
				}
			}
			n++;
		}
	return n;
}

/* draws one label (when draw), returns its width */
static int drawref(const GRef *r, uint32_t lc, int x, int y, int lh, int maxw, int draw)
{
	WCHAR wn[80], wr[40] = L"";
	int px = MulDiv(5, dpi, 96), cell = lh, rad = MulDiv(7, dpi, 96);
	SIZE s, s2 = { 0, 0 };
	u2w(r->name, wn, 80);
	SelectObject(memdc, r->bold ? uibold : uifont);
	GetTextExtentPoint32W(memdc, wn, (int)wcslen(wn), &s);
	if (r->remote) {
		const char *sl = strchr(r->remote, '/');
		char rem[40];
		size_t k = sl ? (size_t)(sl - r->remote) : 0;
		if (k >= sizeof rem) k = sizeof rem - 1;
		memcpy(rem, r->remote, k);
		rem[k] = 0;
		u2w(rem, wr, 40);
		SelectObject(memdc, uifont);
		GetTextExtentPoint32W(memdc, wr, (int)wcslen(wr), &s2);
	}
	int lw = cell + px + (int)s.cx + px + (r->remote ? (int)s2.cx + 2 * px : 0);
	if (lw > maxw && r->remote) { /* tight: the "origin" part goes first */
		GRef nr = *r;
		nr.remote = NULL;
		return drawref(&nr, lc, x, y, lh, maxw, draw);
	}
	if (lw > maxw) lw = maxw;
	if (!draw || lw < cell + px + 4) return lw;
	int bgl = (int)(((lc >> 16 & 255) * 299 + (lc >> 8 & 255) * 587 + (lc & 255) * 114) / 1000);
	uint32_t ic = bgl > 150 ? 0x202020 : 0xffffff, body = mix(lc, cfg.bg, 16), rem = mix(lc, cfg.bg, 8);
	int nameend = x + lw - (r->remote ? (int)s2.cx + 2 * px : 0);
	HRGN rg = CreateRoundRectRgn(x, y, x + lw + 1, y + lh + 1, rad, rad);
	SaveDC(memdc);
	ExtSelectClipRgn(memdc, rg, RGN_AND);
	fillrect(x, y, lw, lh, body);
	if (r->remote) fillrect(nameend, y, x + lw - nameend, lh, rem);
	fillrect(x, y, cell, lh, lc);
	if (r->remote) fillrect(nameend, y, 1, lh, lc);
	RestoreDC(memdc, -1);
	DeleteObject(rg);
	gicon(r->kind, x, y, cell, ic);
	HPEN pen = CreatePen(r->kind == REF_REMOTE && !r->remote ? PS_DOT : PS_SOLID, 1, cref(lc));
	HGDIOBJ op = SelectObject(memdc, pen), ob = SelectObject(memdc, GetStockObject(NULL_BRUSH));
	RoundRect(memdc, x, y, x + lw, y + lh, rad, rad);
	SelectObject(memdc, ob);
	SelectObject(memdc, op);
	DeleteObject(pen);
	sidetext(wn, x + cell + px, y, nameend - (x + cell + px) - px, lh, r->bold ? uibold : uifont, cfg.fg, DT_LEFT);
	if (r->remote) sidetext(wr, nameend + px, y, x + lw - nameend - 2 * px, lh, uifont, mix(cfg.fg, cfg.bg, 60), DT_LEFT);
	return lw;
}

/* ---- drawing ---- */

static uint32_t grow_bg(int k)
{
	int off = gunc > 0;
	if (gsel[0] && ((gsel[0] == '*' && off && k == 0) || (gsel[0] != '*' && k - off >= 0 && k - off < gn && !strcmp(gcm[k - off].hash, gsel))))
		return cfg.sel;
	if (k == ghover) return mix(cfg.fg, cfg.bg, 9);
	return cfg.bg;
}

static void drawband(const GLay *L, int by)
{
	GBand b;
	WCHAR t[40];
	band_rects(L, by, &b);
	SelectObject(memdc, uifont);
	SetTextColor(memdc, cref(cfg.fg));
	{
		RECT r = { b.lx, b.ly, b.lx + b.lw, b.ly + b.lh };
		DrawTextW(memdc, gband_text(), -1, &r, DT_WORDBREAK | DT_NOPREFIX);
	}
	if (!gdet.ok) return;
	uint32_t muted = mix(cfg.fg, cfg.bg, 62);
	int ind = MulDiv(14, dpi, 96);
	for (int i = 0; i < gdet.nt; i++) {
		const GTree *tl = &gdet.t[i];
		int y = b.ty + i * b.linh, x = b.tx + tl->depth * ind;
		if (tl->fi < 0) {
			sidetext(L"▾", x, y, ind, b.linh, uifont, muted, DT_LEFT);
			sidetext(tl->name, x + ind, y, b.tw - tl->depth * ind - ind, b.linh, uifont, cfg.fg, DT_LEFT);
			continue;
		}
		const GFile *f = &gdet.f[tl->fi];
		uint32_t sc = f->st == 'A' ? cfg.c[2] : f->st == 'D' ? cfg.c[1] : f->st == 'R' ? cfg.c[4] : cfg.c[3];
		int statw = 0;
		t[0] = (WCHAR)f->st; t[1] = 0;
		sidetext(t, x, y, ind, b.linh, uibold, sc, DT_LEFT);
		if (f->add >= 0) {
			WCHAR ad[16], de[16];
			SIZE s1, s2;
			_snwprintf(ad, 16, L"+%d", f->add); ad[15] = 0;
			_snwprintf(de, 16, L"-%d", f->del); de[15] = 0;
			SelectObject(memdc, uifont);
			GetTextExtentPoint32W(memdc, ad, (int)wcslen(ad), &s1);
			GetTextExtentPoint32W(memdc, de, (int)wcslen(de), &s2);
			sidetext(de, b.tx + b.tw - (int)s2.cx, y, (int)s2.cx, b.linh, uifont, cfg.c[1], DT_RIGHT);
			sidetext(ad, b.tx + b.tw - (int)s2.cx - (int)s1.cx - MulDiv(6, dpi, 96), y, (int)s1.cx, b.linh, uifont, cfg.c[2], DT_RIGHT);
			statw = (int)(s1.cx + s2.cx) + MulDiv(12, dpi, 96);
		}
		sidetext(tl->name, x + ind, y, b.tw - tl->depth * ind - ind - statw, b.linh, uifont, cfg.fg, DT_LEFT);
	}
}

static void drawgraphlist(void)
{
	int x = grect.left, y = grect.top, w = grect.right - grect.left, h = grect.bottom - grect.top;
	if (!memdc || !pix || w <= 0 || h <= 0) return;
	fillbg(x, y, w, h);
	SaveDC(memdc);
	IntersectClipRect(memdc, x, y, x + w, y + h);
	SetTextAlign(memdc, TA_LEFT | TA_TOP);
	if (gn == 0 && gunc == 0) {
		int m = MulDiv(12, dpi, 96);
		RECT r = { x + m, y + m, x + w - m, y + h };
		SelectObject(memdc, uifont);
		SetTextColor(memdc, cref(mix(cfg.fg, cfg.bg, 75)));
		DrawTextW(memdc, gmsg, -1, &r, DT_WORDBREAK | DT_NOPREFIX);
		SetTextAlign(memdc, TA_LEFT | TA_BASELINE);
		RestoreDC(memdc, -1);
		return;
	}
	GLay L;
	glay(&L);
	int rh = growh(), vy = y + rh, nr = gnrows(), off = gunc > 0, ke = gselrow(), hb = ke >= 0 ? gbandh(&L) : 0;
	int sbw = MulDiv(4, dpi, 96), cwid = gcolw(), g = MulDiv(8, dpi, 96);
	float hw = (float)dpi / 96.f, rad = 4.f * (float)dpi / 96.f;
	uint32_t muted = mix(cfg.fg, cfg.bg, 62), strip = mix(cfg.fg, cfg.bar, 8);
	int first = 0, last = nr - 1;
	/* rows that are on screen */
	while (first < nr && vy + growtop(first, ke, hb) + rh - gscroll <= vy) first++;
	while (last > first && vy + growtop(last, ke, hb) - gscroll >= y + h) last--;
	#define ROWY(k) (vy + growtop((k), ke, hb) - gscroll)

	/* the header: Graph | Description | Date | Author | Commit */
	fillrect(x, y, w, rh, strip);
	fillrect(x, y + rh - 1, w, 1, mix(cfg.c[8], cfg.bar, 50));
	{
		struct { const WCHAR *t; int x, w; } hd[5] = { { L"Graph", L.lanel, L.laner - L.lanel }, { L"Description", L.xdesc, L.descw },
			{ L"Date", L.xdate, L.wdate }, { L"Author", L.xauth, L.wauth }, { L"Commit", L.xcom, L.wcom } };
		for (int i = 0; i < 5; i++) {
			if (hd[i].w <= 0) continue;
			sidetext(hd[i].t, hd[i].x, y, hd[i].w, rh, uibold, mix(cfg.fg, strip, 80), DT_LEFT);
			if (i > 0) fillrect(hd[i].x - MulDiv(5, dpi, 96), y + rh / 4, 1, rh / 2, mix(cfg.c[8], strip, 60));
		}
	}
	IntersectClipRect(memdc, x, vy, x + w, y + h);

	for (int k = first; k <= last; k++) { /* backgrounds, and the band */
		uint32_t bg = grow_bg(k);
		if (bg != cfg.bg) fillrect(x, ROWY(k), w, rh, bg);
		if (k == ke && hb > 0) {
			fillrect(x, ROWY(k) + rh, w, hb, mix(cfg.sel, cfg.bg, 45));
			fillrect(x, ROWY(k) + rh + hb - 1, w, 1, mix(cfg.c[8], cfg.bg, 40));
		}
	}
	GdiFlush(); /* the lines and dots are written into the pixels directly */
	RECT lc = { x, vy, L.laner + g / 2, y + h };
	int hrow = 0, hcol = 0; /* the row of HEAD's commit, and its column */
	for (int i = 0; i < gn; i++) {
		int hd = 0;
		for (int r = 0; r < gcm[i].nref; r++) hd |= gcm[i].ref[r].kind == REF_HEAD;
		if (hd) { hrow = i; hcol = grw[i].col; break; }
	}
	for (int k = first; k <= last; k++) {
		int top = ROWY(k), mid = top + rh / 2, bot = top + rh;
		if (k < off) { /* "Uncommitted Changes": a grey ring, joined to HEAD's commit by a dotted line */
			float dx = (float)(L.lanel + hcol * cwid + cwid / 2), y1 = (float)(ROWY(hrow + off) + rh / 2);
			uint32_t grey = 0x808080;
			for (float yy = (float)mid + rad + 2.f * hw; yy < y1 - rad - hw; yy += 5.f * hw)
				lane_line(dx, yy, dx, yy + 2.f * hw < y1 ? yy + 2.f * hw : y1, grey, hw, lc);
			aa_disc(dx, (float)mid, rad + .5f, 0.f, grow_bg(k), lc);
			aa_disc(dx, (float)mid, rad + .5f, rad - 1.5f * hw, grey, lc);
			continue;
		}
		const GraphRow *r = &grw[k - off];
		float dotx = (float)(L.lanel + r->col * cwid + cwid / 2);
		for (int j = 0; j < r->nup; j++)
			lane_line((float)(L.lanel + r->up[j].from * cwid + cwid / 2), (float)top, (float)(L.lanel + r->up[j].to * cwid + cwid / 2),
			          (float)mid, lanecolor(r->up[j].color), hw, lc);
		for (int j = 0; j < r->ndown; j++) {
			float xb = (float)(L.lanel + r->down[j].to * cwid + cwid / 2);
			lane_line((float)(L.lanel + r->down[j].from * cwid + cwid / 2), (float)mid, xb, (float)bot, lanecolor(r->down[j].color), hw, lc);
			if (k == ke && hb > 0) lane_line(xb, (float)bot, xb, (float)(bot + hb), lanecolor(r->down[j].color), hw, lc); /* through the band */
		}
		int head = 0;
		for (int j = 0; j < gcm[k - off].nref; j++) head |= gcm[k - off].ref[j].kind == REF_HEAD;
		if (head) { /* the checked-out commit: a ring with the background inside */
			aa_disc(dotx, (float)mid, rad + .5f, 0.f, grow_bg(k), lc);
			aa_disc(dotx, (float)mid, rad + .5f, rad - 1.5f * hw, lanecolor(r->color), lc);
		} else {
			aa_disc(dotx, (float)mid, rad, 0.f, lanecolor(r->color), lc);
		}
	}

	int lh = rh - MulDiv(8, dpi, 96), gap = MulDiv(4, dpi, 96);
	for (int k = first; k <= last; k++) {
		int top = ROWY(k), rx = L.xdesc, right = L.xdesc + L.descw - gap;
		WCHAR ws[256];
		if (k < off) {
			_snwprintf(ws, 256, L"Uncommitted Changes (%d)", gunc);
			ws[255] = 0;
			sidetext(ws, rx, top, right - rx, rh, gfont, muted, DT_LEFT);
			if (L.wcom) sidetext(L"*", L.xcom, top, L.wcom, rh, uifont, muted, DT_LEFT);
			continue;
		}
		const GitCommit *c = &gcm[k - off];
		int merge = c->nparent > 1;
		/* labels first, using up to 60% of the Description column */
		GRef refs[GRAPH_MAXREF];
		int nrf = grefs(c, refs, GRAPH_MAXREF);
		uint32_t lcol = lanecolor(grw[k - off].color);
		for (int j = 0; j < nrf; j++) {
			int room = L.descw * 60 / 100 - (rx - L.xdesc);
			if (room < MulDiv(40, dpi, 96)) {
				WCHAR more[16];
				SIZE s;
				_snwprintf(more, 16, L"+%d", nrf - j);
				more[15] = 0;
				SelectObject(memdc, uifont);
				GetTextExtentPoint32W(memdc, more, (int)wcslen(more), &s);
				sidetext(more, rx, top, (int)s.cx + gap, rh, uifont, muted, DT_LEFT);
				rx += (int)s.cx + 2 * gap;
				break;
			}
			rx += drawref(&refs[j], lcol, rx, top + (rh - lh) / 2, lh, room, 1) + gap;
		}
		u2w(c->subject, ws, 256);
		if (right - rx > 4) sidetext(ws, rx, top, right - rx, rh, gfont, merge ? muted : cfg.fg, DT_LEFT);
		if (L.wdate) { u2w(c->ago, ws, 256); sidetext(ws, L.xdate, top, L.wdate - gap, rh, uifont, mix(cfg.fg, cfg.bg, 80), DT_LEFT); }
		if (L.wauth) { u2w(c->author, ws, 256); sidetext(ws, L.xauth, top, L.wauth - gap, rh, uifont, mix(cfg.fg, cfg.bg, 80), DT_LEFT); }
		if (L.wcom) {
			WCHAR hs[9];
			for (int j = 0; j < 8; j++) hs[j] = (WCHAR)(unsigned char)c->hash[j];
			hs[8] = 0;
			sidetext(hs, L.xcom, top, L.wcom, rh, uifont, mix(cfg.fg, cfg.bg, 80), DT_LEFT);
		}
	}
	if (ke >= 0 && hb > 0) drawband(&L, ROWY(ke) + rh);
	int total = gcontent_h(&L), view = h - rh;
	if (total > view) { /* a thin scroll bar */
		int th = (int)((long long)view * view / total), ty;
		if (th < MulDiv(16, dpi, 96)) th = MulDiv(16, dpi, 96);
		ty = vy + (int)((long long)(view - th) * gscroll / (total - view));
		fillrect(x + w - sbw - 1, ty, sbw, th, mix(cfg.c[8], cfg.bg, 55));
	}
	#undef ROWY
	SetTextAlign(memdc, TA_LEFT | TA_BASELINE);
	RestoreDC(memdc, -1);
}

static void drawgraphhead(void)
{
	WCHAR p[300];
	if (!memdc || !gdiff_open || ghead.bottom <= ghead.top) return;
	u2w(gdiff_path, p, 300);
	SetTextAlign(memdc, TA_LEFT | TA_TOP);
	memohead(ghead.left, ghead.top, ghead.right - ghead.left, ghead.bottom - ghead.top, p, L"Esc");
	SetTextAlign(memdc, TA_LEFT | TA_BASELINE);
}

static void drawgraphtab(void)
{
	drawgraphlist();
	drawgraphhead();
	if (gdiff_open) drawframe(diffp);
}

/* paint the table and the heading again (a click, the wheel, new commits) */
static void graph_redraw(void)
{
	if (!memdc || !rvis || rtab != 2) return;
	drawgraphlist();
	drawgraphhead();
	InvalidateRect(hwnd, NULL, FALSE);
}

static int graph_active(void) { return rvis && rtab == 2 && (gn > 0 || gunc > 0); }

/* the row at (px, py), or -1 (the header, the band and the empty space are not rows) */
static int graph_hit(int px, int py)
{
	if (!graph_active() || px < grect.left || px >= grect.right || py < grect.top + growh() || py >= grect.bottom) return -1;
	GLay L;
	glay(&L);
	int rh = growh(), rel = py - grect.top - rh + gscroll, ke = gselrow(), hb = ke >= 0 ? gbandh(&L) : 0, k;
	if (ke >= 0 && rel >= (ke + 1) * rh && rel < (ke + 1) * rh + hb) return -1;
	k = ke >= 0 && rel >= (ke + 1) * rh + hb ? (rel - hb) / rh : rel / rh;
	return k >= 0 && k < gnrows() ? k : -1;
}

/* the file (index in gdet.f) at (px, py) inside the open band, or -1 */
static int graph_filehit(int px, int py)
{
	int ke = gselrow();
	if (!graph_active() || ke < 0 || !gdet.ok || px < grect.left || px >= grect.right || py < grect.top + growh()) return -1;
	GLay L;
	glay(&L);
	GBand b;
	band_rects(&L, grect.top + growh() + (ke + 1) * growh() - gscroll, &b);
	if (px < b.tx || px >= b.tx + b.tw || py < b.ty) return -1;
	int i = (py - b.ty) / b.linh;
	return i >= 0 && i < gdet.nt && gdet.t[i].fi >= 0 ? gdet.t[i].fi : -1;
}

static void drawsides(void)
{
	int d = divw(), rx = mx + mw;
	uint32_t line = mix(cfg.c[8], cfg.bar, 45);
	drawleft(mx - d);
	if (mx > 0) fillrect(mx - d, 0, d, wh, line);
	if (rx < ww) fillrect(rx, 0, d, wh, line);
	drawframe(edp ? edp : mainp);
	int x0 = rightx(), w = ww - x0;
	if (w <= 0) return;
	if (!rvis) { fillrect(x0, 0, w, wh, cfg.bar); return; }
	drawtabs(x0, w);
	if (rtab == 1) drawmemo(x0, tbh, w, wh - tbh);
	else if (rtab == 2) drawgraphtab();
	else drawframe(rtermp);
}

static void settitle(void)
{
	WCHAR t[300];
	Term *m = mainp->t;
	if (m->title[0] && MultiByteToWideChar(CP_UTF8, 0, m->title, -1, t, 300)) SetWindowTextW(hwnd, t);
	else SetWindowTextW(hwnd, L"nterm");
}

static void follow_shell(void);

static void renderpane(Pane *p)
{
	Term *t = p->t;
	usepane(p);
	if (p->lastcy >= 0 && p->lastcy < t->rows) t->dirty[p->lastcy] = 1;
	t->dirty[t->cy] = 1;
	for (int y = 0; y < t->rows; y++) {
		if (!t->dirty[y]) continue;
		drawrow(y);
		t->dirty[y] = 0;
	}
	drawcursor();
	p->lastcy = t->cy;
}

static void render(void)
{
	if (!memdc || !mainp) return;
	Pane *ps[NPANES] = { mainp, rtermp, diffp, thinkp, toolp, edp };
	for (int i = 0; i < NPANES; i++)
		if (visible(ps[i])) renderpane(ps[i]);
	usepane(focusp);
	follow_shell(); /* the title, and where the shell is now */
	InvalidateRect(hwnd, NULL, FALSE);
}

static void schedule(void)
{
	if (!timer_on) { SetTimer(hwnd, TIMER_DRAW, 4, NULL); timer_on = 1; }
}

static void makebuffer(void)
{
	HDC dc = GetDC(hwnd);
	if (!memdc) {
		memdc = CreateCompatibleDC(dc);
		SetBkMode(memdc, TRANSPARENT);
		SetTextAlign(memdc, TA_LEFT | TA_BASELINE);
	}
	HBITMAP nb = mkdib(ww, wh, &pix);
	ReleaseDC(hwnd, dc);
	if (!nb) fatal(L"out of memory");
	SelectObject(memdc, nb);
	if (membmp) DeleteObject(membmp);
	membmp = nb;
	fillrect(0, 0, ww, wh, cfg.bg);
	if (cfg.glass) { /* the window gets memdc's pixels through this one, with alpha */
		if (!outdc) outdc = CreateCompatibleDC(NULL);
		HBITMAP ob = mkdib(ww, wh, &outpix);
		if (!ob || !outdc) { if (ob) DeleteObject(ob); outpix = NULL; return; }
		SelectObject(outdc, ob);
		if (outbmp) DeleteObject(outbmp);
		outbmp = ob;
	}
}

static void style_titlebar(void)
{
	if (!pDwmSet) return;
	unsigned bg = cfg.bg;
	BOOL dark = ((bg >> 16 & 255) * 299 + (bg >> 8 & 255) * 587 + (bg & 255) * 114) / 1000 < 128;
	COLORREF cap = cref(cfg.bg), txt = cref(cfg.fg);
	pDwmSet(hwnd, 20, &dark, sizeof dark); /* DWMWA_USE_IMMERSIVE_DARK_MODE */
	if (!cfg.glass) pDwmSet(hwnd, 35, &cap, sizeof cap); /* DWMWA_CAPTION_COLOR (Windows 11); glass keeps the backdrop */
	pDwmSet(hwnd, 36, &txt, sizeof txt);   /* DWMWA_TEXT_COLOR (Windows 11) */
}

/* split the window into left / main / right from lay_l and lay_r */
static void columns(void)
{
	int minside = 0, minmain = 2 * pad + 20 * face[0].cw;
	int l = MulDiv(ww, lay_l, 1000), r = MulDiv(ww, lay_r, 1000);
	if (l < minside) l = minside;
	if (r < minside) r = minside;
	/* the right column holds the commit graph: keep it readable on a small window (when it is wanted at all
	 * and the main column still keeps its minimum) */
	int minright = lay_r >= 100 ? MulDiv(300, dpi, 96) : 0;
	if (r < minright && ww - l - minright >= minmain) r = minright;
	if (ww - l - r < minmain) { /* window too narrow: shrink the sides evenly */
		int over = minmain - (ww - l - r), sum = l + r;
		if (sum > 0) { l -= MulDiv(over, l, sum); r -= MulDiv(over, r, sum); }
		if (l < 0) l = 0;
		if (r < 0) r = 0;
	}
	mx = l;
	mw = ww - l - r;
	if (mw < 1) mw = 1;
}

static void diff_fill(int cols, int rows);
static void dump_side(void);
static void watch_stop(void);

/* place a pane and size its grid to the area */
static void fitpane(Pane *p, int x, int y, int w, int h)
{
	p->x = x; p->y = y; p->w = w; p->h = h;
	int cols = (w - 2 * pad) / pface(p)->cw, rows = (h - 2 * pad) / pface(p)->ch;
	if (cols < 2) cols = 2;
	if (rows < 1) rows = 1;
	if (cols != p->t->cols || rows != p->t->rows) {
		if (p == diffp) {
			diff_fill(cols, rows); /* git log lines are cut, not wrapped: lay them out again */
		} else {
			term_resize(p->t, cols, rows);
			if (p->pc) {
				COORD sz = { (SHORT)cols, (SHORT)rows };
				pResizePC(p->pc, sz);
			}
		}
	}
	term_dirty_all(p->t);
	p->lastcy = -1;
}

/* recompute the grid from the window size (after a resize, font or layout change) */
static void relayout(void)
{
	if (ww <= 0 || wh <= 0 || !mainp) return;
	makebuffer();
	columns();
	build_bg(mx, mw);
	int x0 = rightx(), rw = ww - x0;
	tbh = MulDiv(30, dpi, 96);
	rvis = rw >= 2 * pad + 8 * face[1].cw && wh >= tbh + 2 * pad + 2 * face[1].ch;
	fitpane(mainp, mx, 0, mw, wh);
	if (edp) fitpane(edp, mx, 0, mw, wh);
	if (rvis) {
		fitpane(rtermp, x0, tbh, rw, wh - tbh);
		/* the graph tab: the table fills it; while a file's diff is open the table takes 55%, then a heading, then the diff */
		int avail = wh - tbh, gh = gdiff_open ? MulDiv(22, dpi, 96) : 0, gl = gdiff_open ? avail * 55 / 100 : avail, gd = avail - gl - gh;
		if (gdiff_open && gd < 2 * pad + 2 * face[1].ch) { gd = 2 * pad + 2 * face[1].ch; gl = avail - gh - gd; if (gl < 0) gl = 0; }
		if (!gdiff_open) gd = 2 * pad + 2 * face[1].ch; /* not shown: any size will do */
		SetRect(&grect, x0, tbh, x0 + rw, tbh + gl);
		SetRect(&ghead, x0, tbh + gl, x0 + rw, tbh + gl + gh);
		graph_clamp();
		fitpane(diffp, x0, tbh + gl + gh, rw, gd);
		int hh = MulDiv(22, dpi, 96), mh = wh - tbh - 2 * hh, th = mh * 6 / 10;
		fitpane(thinkp, x0, tbh + hh, rw, th);
		fitpane(toolp, x0, tbh + 2 * hh + th, rw, mh - th);
	} else if (focusp != mainp && focusp != edp) {
		focusp = mainp;
	}
	drawsides();
	render();
	dump_side(); /* the geometry may have changed */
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

static void setopacity(int pct)
{
	opacity = pct < 20 ? 20 : pct > 100 ? 100 : pct;
	LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	if (opacity < 100) {
		SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
		SetLayeredWindowAttributes(hwnd, 0, (BYTE)(opacity * 255 / 100), LWA_ALPHA);
	} else if (ex & WS_EX_LAYERED) {
		SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
	}
}

/* NTERM_DUMP=path: write the final screen as UTF-8 text on exit (used by the CI smoke test).
 * NTERM_DUMP_OPEN=path: the same for the editor laid over the main column, when it closes */
static void writescreen(FILE *f, Term *t)
{
	for (int y = 0; y < t->rows; y++) {
		int n;
		const Cell *l = term_line(t, y, &n);
		while (n > 0 && (l[n - 1].cp == ' ' || l[n - 1].cp == 0)) n--;
		for (int x = 0; x < n; x++) {
			char b[4];
			if (l[x].attr & A_WDUMMY) continue;
			fwrite(b, 1, utf8_encode(l[x].cp ? l[x].cp : ' ', b), f);
		}
		fputc('\n', f);
	}
}

static void dumpscreen(Term *t, const WCHAR *var)
{
	WCHAR path[MAX_PATH];
	if (!GetEnvironmentVariableW(var, path, MAX_PATH)) return;
	FILE *f = _wfopen(path, L"wb");
	if (!f) return;
	writescreen(f, t);
	fclose(f);
}

/* ---------- panes ---------- */

static Pane *newpane(void)
{
	Pane *p = calloc(1, sizeof *p);
	if (!p) return NULL;
	p->id = nextid++;
	p->lastcy = -1;
	InitializeCriticalSection(&p->lock);
	p->t = term_new(cfg.cols, cfg.rows, cfg.scrollback, ttywrite, p);
	if (!p->t) { DeleteCriticalSection(&p->lock); free(p); return NULL; }
	term_set_colors(p->t, cfg.c, cfg.fg, cfg.bg, cfg.cursor);
	term_set_selection_color(p->t, cfg.sel);
	return p;
}

/* end the pane's process and close its handles */
static void stoppane(Pane *p)
{
	if (!p->pty) return;
	TerminateProcess(p->proc, 0);
	if (p->pc) { pClosePC(p->pc); p->pc = NULL; }
	HANDLE th[2] = { p->rth, p->wth };
	WaitForMultipleObjects(2, th, TRUE, 3000);
	CloseHandle(p->rth); CloseHandle(p->wth); CloseHandle(p->proc);
	CloseHandle(p->pin); CloseHandle(p->pout);
	p->pty = 0;
}

static void freepane(Pane *p)
{
	if (!p) return;
	stoppane(p);
	DeleteCriticalSection(&p->lock);
	term_free(p->t);
	free(p->buf);
	free(p);
}

static void say(Pane *p, const char *msg)
{
	term_write(p->t, msg, strlen(msg));
	schedule();
}

static void graph_refresh(void);
static void graph_reset(void);
static void memo_pick(void);

static int openpanes(void)
{
	mainp = newpane();
	rtermp = newpane();
	diffp = newpane();
	thinkp = newpane();
	toolp = newpane();
	if (!mainp || !rtermp || !diffp || !thinkp || !toolp) return 0;
	focusp = mainp; usepane(mainp);
	RECT cr;
	GetClientRect(hwnd, &cr);
	ww = cr.right; wh = cr.bottom;
	relayout(); /* before spawn: the grids take the window's size */
	if (!spawn(mainp, startcmd, NULL)) return 0;
	if (!spawn(rtermp, cfg.sideshell, NULL)) {
		rtermp->dead = 1;
		say(rtermp, "\033[90m[side_shell を起動できませんでした。nterm.ini を確かめてください]\033[0m\r\n");
	}
	settitle();
	graph_reset(); /* the message of an empty graph, and the hint in the diff */
	graph_refresh();
	memo_pick();
	return 1;
}

static void closeall(void)
{
	watch_stop();
	freepane(edp); edp = NULL;
	freepane(rtermp); rtermp = NULL;
	freepane(diffp); diffp = NULL;
	freepane(thinkp); thinkp = NULL;
	freepane(toolp); toolp = NULL;
	freepane(mainp); mainp = NULL;
	focusp = DP = selp = NULL;
	DestroyWindow(hwnd);
}

static void setfocus(Pane *p)
{
	if (!p || p == focusp || (p != mainp && !visible(p))) return; /* mainp may take the keyboard while covered */
	term_focus(focusp->t, 0);
	focusp = p;
	term_focus(p->t, 1);
	resetblink();
	schedule();
}

static void settab(int i)
{
	if (i == rtab) return;
	rtab = i;
	if (focusp == rtermp && i != 0) setfocus(mainp);
	drawsides();
	render();
	dump_side();
}

/* ---------- the commit graph: git on threads, the details band, the diff, and a watcher on the .git folders ---------- */

/* what a git thread hands to the window (freed there): up to three outputs */
typedef struct { int gen, ok; size_t len, len2, len3; char *buf, *buf2, *buf3; } GitRes;

static int graph_busy;
static int graph_gen = 1;   /* bumped when the folder changes, so a late answer for the old folder is dropped */
static int detail_gen;
static unsigned long long graph_sig = 1; /* never a real signature, so the first check runs git */
static char *difftext;                   /* the last diff output, or NULL */
static size_t difflen;
static const char *diffmsg = "";         /* what to say when there is no output (UTF-8) */
static int diff_gen;

static void gitres_free(GitRes *r)
{
	if (!r) return;
	free(r->buf); free(r->buf2); free(r->buf3);
	free(r);
}

/* run `cmd` (it may be changed) in dir with stdout and stderr in a pipe; keeps at most `limit` bytes. Returns the
 * output NUL terminated (never NULL unless out of memory), *ok = 0 when the program could not be started */
static char *run_git(const WCHAR *dir, WCHAR *cmd, size_t limit, size_t *outlen, int *ok)
{
	SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
	HANDLE r, w;
	char *buf = NULL;
	size_t len = 0, cap = 0;
	*ok = 0;
	if (CreatePipe(&r, &w, &sa, 0)) {
		SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
		STARTUPINFOW si;
		PROCESS_INFORMATION pi;
		ZeroMemory(&si, sizeof si);
		si.cb = sizeof si;
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdOutput = si.hStdError = w;
		si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
		BOOL started = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, dir && dir[0] ? dir : NULL, &si, &pi);
		CloseHandle(w);
		if (started) {
			char b[8192];
			DWORD n;
			*ok = 1;
			while (ReadFile(r, b, sizeof b, &n, NULL) && n) {
				if (len + n > limit) continue; /* keep reading so git can finish, but stop storing */
				if (len + n + 1 > cap) {
					char *nb = realloc(buf, cap = (len + n + 1) * 2);
					if (!nb) break;
					buf = nb;
				}
				memcpy(buf + len, b, n);
				len += n;
			}
			WaitForSingleObject(pi.hProcess, 5000);
			CloseHandle(pi.hProcess);
			CloseHandle(pi.hThread);
		}
		CloseHandle(r);
	}
	if (!buf) buf = malloc(1);
	if (buf) buf[len] = 0; else len = 0;
	*outlen = len;
	return buf;
}

static void post_git(UINT msg, int gen, int ok, char *b1, size_t l1, char *b2, size_t l2, char *b3, size_t l3)
{
	GitRes *res = calloc(1, sizeof *res);
	if (res) { res->gen = gen; res->ok = ok; res->buf = b1; res->len = l1; res->buf2 = b2; res->len2 = l2; res->buf3 = b3; res->len3 = l3; }
	if (!res || !PostMessageW(hwnd, msg, 0, (LPARAM)res)) {
		if (res) gitres_free(res);
		else { free(b1); free(b2); free(b3); }
	}
}

typedef struct { WCHAR dir[MAX_PATH]; int gen, mode; char hash[72], path[300]; } GitJob;

/* the commits (Date is the 6th field: Git Graph shows "30 Nov 2026 14:50"), and the work tree's changes */
static DWORD WINAPI graph_thread(LPVOID arg)
{
	GitJob *j = arg;
	WCHAR c1[] = L"git --no-pager log --exclude=refs/stash --all --date-order \"--date=format-local:%d %b %Y %H:%M\" "
	             L"--format=%H%x1f%P%x1f%D%x1f%s%x1f%an%x1f%ad -n 1000";
	WCHAR c2[] = L"git --no-optional-locks --no-pager -c core.quotepath=off status --porcelain -z";
	size_t l1, l2 = 0;
	int ok, ok2;
	char *b1 = run_git(j->dir, c1, 8u << 20, &l1, &ok);
	char *b2 = ok ? run_git(j->dir, c2, 4u << 20, &l2, &ok2) : NULL;
	post_git(WM_GRAPH, j->gen, ok, b1, l1, b2, l2, NULL, 0);
	free(j);
	return 0;
}

/* the details of one commit: the message and who, the line counts, the letters (A M D R) */
static DWORD WINAPI detail_thread(LPVOID arg)
{
	GitJob *j = arg;
	WCHAR h[72], c1[400], c2[300], c3[300];
	size_t l1, l2 = 0, l3 = 0;
	int ok, ok2;
	for (int i = 0; i < 72; i++) h[i] = (WCHAR)(unsigned char)j->hash[i];
	_snwprintf(c1, 400, L"git --no-pager show -s \"--date=format:%%d %%b %%Y %%H:%%M:%%S %%z\" "
	                    L"--format=%%H%%x1f%%P%%x1f%%an%%x1f%%ae%%x1f%%cn%%x1f%%ce%%x1f%%ad%%x1f%%B %ls", h);
	_snwprintf(c2, 300, L"git --no-pager -c core.quotepath=off show -m --first-parent --format= --numstat -z -M %ls", h);
	_snwprintf(c3, 300, L"git --no-pager -c core.quotepath=off show -m --first-parent --format= --name-status -z -M %ls", h);
	c1[399] = c2[299] = c3[299] = 0;
	char *b1 = run_git(j->dir, c1, 1u << 20, &l1, &ok);
	char *b2 = ok ? run_git(j->dir, c2, 4u << 20, &l2, &ok2) : NULL;
	char *b3 = ok ? run_git(j->dir, c3, 4u << 20, &l3, &ok2) : NULL;
	post_git(WM_DETAIL, j->gen, ok, b1, l1, b2, l2, b3, l3);
	free(j);
	return 0;
}

/* a file's diff: mode 0 a commit's, 1 the work tree against HEAD, 2 a file git does not know yet */
static DWORD WINAPI diff_thread(LPVOID arg)
{
	GitJob *j = arg;
	WCHAR cmd[800], h[72], p[300];
	size_t len;
	int ok;
	for (int i = 0; i < 72; i++) h[i] = (WCHAR)(unsigned char)j->hash[i];
	u2w(j->path, p, 300);
	if (j->mode == 0) _snwprintf(cmd, 800, L"git --no-pager -c core.quotepath=off show -m --first-parent --format= --color=always %ls -- \"%ls\"", h, p);
	else if (j->mode == 1) _snwprintf(cmd, 800, L"git --no-pager -c core.quotepath=off diff HEAD --color=always -- \"%ls\"", p);
	else _snwprintf(cmd, 800, L"git --no-pager -c core.quotepath=off diff --no-index --color=always -- NUL \"%ls\"", p);
	cmd[799] = 0;
	char *buf = run_git(j->dir, cmd, 2u << 20, &len, &ok);
	post_git(WM_DIFF, j->gen, ok, buf, len, NULL, 0, NULL, 0);
	free(j);
	return 0;
}

/* write one line of git output, cut at `cols` cells. Escape sequences (colors) pass through;
 * a wide character counts two cells. Without this the terminal would pile the overflow into
 * the last cell, since autowrap is off */
static void cutline(Term *t, const char *s, size_t n, int cols)
{
	size_t i = 0;
	int used = 0;
	while (i < n) {
		unsigned char c = (unsigned char)s[i];
		if (c == 0x1b) { /* ESC [ ... final byte */
			i++;
			if (i < n && s[i] == '[') {
				i++;
				while (i < n && !((unsigned char)s[i] >= 0x40 && (unsigned char)s[i] <= 0x7e)) i++;
			}
			if (i < n) i++;
			continue;
		}
		uint32_t cp = c;
		size_t len = 1;
		if (c >= 0xf0) { cp = c & 7; len = 4; }
		else if (c >= 0xe0) { cp = c & 15; len = 3; }
		else if (c >= 0xc0) { cp = c & 31; len = 2; }
		for (size_t k = 1; k < len && i + k < n; k++) cp = cp << 6 | ((unsigned char)s[i + k] & 63);
		int w = cp < 0x20 ? 0 : term_wcwidth(cp);
		if (w < 0) w = 0;
		if (used + w > cols) break;
		used += w;
		i += len;
	}
	term_write(t, s, i < n ? i : n);
	if (i < n) term_write(t, "\033[0m", 4); /* the cut may have dropped a color reset */
}

/* rebuild the diff terminal from the last diff output (or its message), from the top */
static void diff_fill(int cols, int rows)
{
	Term *t = term_new(cols, rows, 20000, ttywrite, diffp);
	if (!t) return;
	term_set_colors(t, cfg.c, cfg.fg, cfg.bg, cfg.cursor);
	term_set_selection_color(t, cfg.sel);
	term_write(t, "\033[?25l", 6); /* no cursor; long lines wrap (the column is narrow) */
	if (difftext && difflen) {
		const char *s = difftext, *e = s + difflen;
		while (s < e) {
			const char *nl = memchr(s, '\n', (size_t)(e - s));
			size_t k = nl ? (size_t)(nl - s) : (size_t)(e - s);
			if (k && s[k - 1] == '\r') k--;
			term_write(t, s, k);
			if (!nl || nl + 1 >= e) break;
			term_write(t, "\r\n", 2);
			s = nl + 1;
		}
	} else {
		char m[300];
		snprintf(m, sizeof m, "\033[37m%s\033[0m", diffmsg);
		term_write(t, m, strlen(m));
	}
	term_scroll_view(t, t->sb_len);
	if (selp == diffp) { selp = NULL; selecting = 0; }
	term_free(diffp->t);
	diffp->t = t;
	term_dirty_all(t);
	diffp->lastcy = -1;
}

/* ---- the details band: parse what the threads brought ---- */

static void gdet_clear(void)
{
	free(gdet.info); free(gdet.f); free(gdet.t);
	memset(&gdet, 0, sizeof gdet);
}

static int cmp_gfile(const void *a, const void *b) { return strcmp(((const GFile *)a)->path, ((const GFile *)b)->path); }

static void tree_add(int depth, int fi, const char *name)
{
	if (gdet.nt == gdet.tcap) {
		int nc = gdet.tcap ? gdet.tcap * 2 : 64;
		GTree *nt = realloc(gdet.t, (size_t)nc * sizeof *nt);
		if (!nt) return;
		gdet.t = nt;
		gdet.tcap = nc;
	}
	gdet.t[gdet.nt].depth = depth;
	gdet.t[gdet.nt].fi = fi;
	u2w(name, gdet.t[gdet.nt].name, 160);
	gdet.nt++;
}

/* sort the files by path and lay them out as a tree: a folder line whenever the folder changes */
static void build_tree(void)
{
	char prev[300] = "";
	free(gdet.t);
	gdet.t = NULL;
	gdet.nt = gdet.tcap = 0;
	if (gdet.nf > 1) qsort(gdet.f, (size_t)gdet.nf, sizeof *gdet.f, cmp_gfile);
	for (int i = 0; i < gdet.nf; i++) {
		const char *p = gdet.f[i].path, *q = prev;
		int depth = 0, same = 1;
		for (;;) {
			const char *sl = strchr(p, '/'), *qs = strchr(q, '/');
			if (!sl) { tree_add(depth, i, p); break; }
			size_t k = (size_t)(sl - p);
			if (!(same && qs && (size_t)(qs - q) == k && !strncmp(p, q, k))) {
				char nm[160];
				same = 0;
				if (k >= sizeof nm) k = sizeof nm - 1;
				memcpy(nm, p, k);
				nm[k] = 0;
				tree_add(depth, -1, nm);
			}
			p = sl + 1;
			q = qs ? qs + 1 : "";
			depth++;
		}
		snprintf(prev, sizeof prev, "%s", gdet.f[i].path);
	}
}

static char letter_of(char s) { return s == 'A' || s == 'D' || s == 'R' ? s : s == 'C' ? 'A' : 'M'; }

/* name-status -z then numstat -z -> gdet.f */
static void parse_files(const char *st, size_t sl, const char *ns, size_t nl)
{
	int cap = 64;
	GFile *f = malloc((size_t)cap * sizeof *f);
	int n = 0;
	if (!f) return;
	for (size_t i = 0; i < sl && n < 3000;) {
		while (i < sl && (st[i] == 0 || st[i] == '\n')) i++;
		if (i >= sl) break;
		const char *tok = st + i, *path;
		i += strlen(tok) + 1;
		path = i < sl ? st + i : "";
		i += strlen(path) + 1;
		if (tok[0] == 'R' || tok[0] == 'C') { /* old name, then the new one */
			path = i < sl ? st + i : "";
			i += strlen(path) + 1;
		}
		if (n == cap) {
			GFile *nf = realloc(f, (size_t)(cap *= 2) * sizeof *f);
			if (!nf) break;
			f = nf;
		}
		memset(&f[n], 0, sizeof f[n]);
		f[n].st = letter_of(tok[0]);
		snprintf(f[n].path, sizeof f[n].path, "%s", path);
		n++;
	}
	for (size_t i = 0; i < nl;) {
		while (i < nl && (ns[i] == 0 || ns[i] == '\n')) i++;
		if (i >= nl) break;
		const char *tok = ns + i, *path, *t1, *t2;
		int a = 0, d = 0;
		i += strlen(tok) + 1;
		t1 = strchr(tok, '\t');
		t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
		if (tok[0] != '-') { a = atoi(tok); d = t1 ? atoi(t1 + 1) : 0; }
		path = t2 ? t2 + 1 : "";
		if (!*path) { /* a rename: old and new follow */
			path = i < nl ? ns + i : "";
			i += strlen(path) + 1;
			path = i < nl ? ns + i : "";
			i += strlen(path) + 1;
		}
		for (int k = 0; k < n; k++)
			if (!strcmp(f[k].path, path)) { f[k].add = a; f[k].del = d; break; }
	}
	gdet.f = f;
	gdet.nf = n;
}

static WCHAR *u8dup(const char *s)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
	WCHAR *w = malloc((size_t)(n > 0 ? n : 1) * sizeof(WCHAR));
	if (w && (n <= 0 || !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n))) w[0] = 0;
	return w;
}

/* "Commit: ...\r\nParents: ...\r\nAuthor: name <mail>\r\nCommitter: ...\r\nDate: ...\r\n\r\nthe message" */
static void build_info(const char *h)
{
	char *f[8] = { 0 }, *copy = _strdup(h), *p = copy;
	if (!copy) return;
	for (int i = 0; i < 8 && p; i++) { /* seven fields, then the message */
		f[i] = p;
		if (i == 7) break;
		p = strchr(p, '\x1f');
		if (p) *p++ = 0;
	}
	if (f[7]) { /* the message without trailing blank lines; \n -> \r\n */
		size_t k = strlen(f[7]);
		while (k && (f[7][k - 1] == '\n' || f[7][k - 1] == '\r' || f[7][k - 1] == ' ')) f[7][--k] = 0;
	}
	size_t cap = strlen(h) * 2 + 512;
	char *t = malloc(cap);
	if (t) {
		char *o = t;
		o += snprintf(t, cap, "Commit: %s\r\nParents: %s\r\nAuthor: %s <%s>\r\nCommitter: %s <%s>\r\nDate: %s\r\n\r\n",
		              f[0] ? f[0] : "", f[1] ? f[1] : "", f[2] ? f[2] : "", f[3] ? f[3] : "", f[4] ? f[4] : "", f[5] ? f[5] : "",
		              f[6] ? f[6] : "");
		for (const char *q = f[7] ? f[7] : ""; *q && (size_t)(o - t) + 3 < cap; q++) {
			if (*q == '\n' && q > (f[7] ? f[7] : "") && q[-1] != '\r') *o++ = '\r';
			if (*q != '\r' || q[1] == '\n') *o++ = *q;
		}
		*o = 0;
		free(gdet.info);
		gdet.info = u8dup(t);
		free(t);
	}
	free(copy);
}

static void detail_done(GitRes *res)
{
	if (res->gen != detail_gen) { gitres_free(res); return; }
	free(gdet.info); free(gdet.f);
	gdet.info = NULL; gdet.f = NULL; gdet.nf = 0;
	if (res->ok) {
		build_info(res->buf ? res->buf : "");
		parse_files(res->buf3 ? res->buf3 : "", res->buf3 ? res->len3 : 0, res->buf2 ? res->buf2 : "", res->buf2 ? res->len2 : 0);
	} else {
		gdet.info = u8dup("git が見つかりません");
	}
	build_tree();
	gdet.ok = 1;
	gitres_free(res);
	graph_clamp();
	graph_redraw();
	dump_side();
}

/* the files of the work tree for the "Uncommitted Changes" band: the same list git status gave */
static void detail_uncommitted(void)
{
	gdet_clear();
	snprintf(gdet.hash, sizeof gdet.hash, "*");
	WCHAR t[80];
	_snwprintf(t, 80, L"Uncommitted Changes (%d)", gunc);
	t[79] = 0;
	gdet.info = _wcsdup(t);
	if (gunc > 0 && gunf) {
		gdet.f = malloc((size_t)gunc * sizeof *gdet.f);
		if (gdet.f) { memcpy(gdet.f, gunf, (size_t)gunc * sizeof *gdet.f); gdet.nf = gunc; }
	}
	build_tree();
	gdet.ok = 1;
}

/* `git status --porcelain -z` -> gunf, gunc */
static void parse_status(const char *s, size_t n)
{
	int cap = 64, k = 0;
	GFile *f = malloc((size_t)cap * sizeof *f);
	if (!f) return;
	for (size_t i = 0; i < n && k < 2000;) {
		const char *tok = s + i;
		size_t tl = strlen(tok);
		i += tl + 1;
		if (tl < 4) continue;
		char x = tok[0], y = tok[1];
		if (x == 'R' || x == 'C') i += strlen(s + i) + 1; /* the old name follows */
		if (k == cap) {
			GFile *nf = realloc(f, (size_t)(cap *= 2) * sizeof *f);
			if (!nf) break;
			f = nf;
		}
		memset(&f[k], 0, sizeof f[k]);
		f[k].untracked = x == '?';
		f[k].st = x == '?' ? 'A' : letter_of(y != ' ' ? y : x);
		f[k].add = f[k].del = -1; /* no counts */
		snprintf(f[k].path, sizeof f[k].path, "%s", tok + 3);
		k++;
	}
	free(gunf);
	gunf = f;
	gunc = k;
}

/* NTERM_DUMP_SIDE=path: write what the graph tab shows as UTF-8 text each time it changes (for tests):
 * the geometry in client pixels, one line per commit, the open band, and the diff terminal's screen */
static void dump_side(void)
{
	WCHAR path[MAX_PATH], tmp[MAX_PATH + 8];
	if (!GetEnvironmentVariableW(L"NTERM_DUMP_SIDE", path, MAX_PATH) || !diffp) return;
	_snwprintf(tmp, MAX_PATH + 8, L"%ls.tmp", path);
	tmp[MAX_PATH + 7] = 0;
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return;
	char u8[MAX_PATH * 3];
	GLay L;
	glay(&L);
	int rh = growh(), ke = gselrow(), hb = ke >= 0 ? gbandh(&L) : 0;
	WideCharToMultiByte(CP_UTF8, 0, side.dir, -1, u8, sizeof u8, NULL, NULL);
	fprintf(f, "# nterm side dump\ndir %s\nclient %d %d\ntab %d visible %d\n", u8, ww, wh, rtab, rvis);
	fprintf(f, "tab-graph %d %d\n", rightx() + (ww - rightx()) * 5 / 6, tbh / 2);
	fprintf(f, "graph-rect %d %d %d %d rowh %d scroll %d\n", (int)grect.left, (int)grect.top, (int)(grect.right - grect.left),
	        (int)(grect.bottom - grect.top), rh, gscroll);
	fprintf(f, "columns date=%d author=%d commit=%d lanes-right=%d\n", L.wdate > 0, L.wauth > 0, L.wcom > 0, L.laner);
	fprintf(f, "rows-top %d (row 0 starts here; the band, when open, pushes later rows down by %d)\n", (int)grect.top + rh - gscroll, hb);
	fprintf(f, "selected %s\ndiff-open %d %s\n", gsel, gdiff_open, gdiff_path);
	fprintf(f, "# graph rows %d lanes %d\n", gn, gcols);
	if (gn == 0 && gunc == 0) {
		WideCharToMultiByte(CP_UTF8, 0, gmsg, -1, u8, sizeof u8, NULL, NULL);
		fprintf(f, "message %s\n", u8);
	}
	if (gunc > 0) fprintf(f, "Uncommitted Changes (%d)\n", gunc);
	for (int i = 0; i < gn; i++) {
		static const char *const kn[] = { "?", "HEAD", "local", "remote", "tag" };
		fprintf(f, "%s col=%d color=%d lanes=%d up=%d down=%d date=[%s] author=[%s] merge=%d refs=[", gcm[i].hash, grw[i].col,
		        grw[i].color, grw[i].ncols, grw[i].nup, grw[i].ndown, gcm[i].ago, gcm[i].author, gcm[i].nparent > 1);
		for (int k = 0; k < gcm[i].nref; k++) {
			int kind = gcm[i].ref[k].kind;
			fprintf(f, "%s%s:%s", k ? ", " : "", kn[kind >= 1 && kind <= 4 ? kind : 0], gcm[i].ref[k].name);
		}
		fprintf(f, "] %s\n", gcm[i].subject);
	}
	if (ke >= 0) {
		GBand b;
		band_rects(&L, grect.top + rh + (ke + 1) * rh - gscroll, &b);
		fprintf(f, "# band for row %d: y %d height %d ok %d\n", ke, b.y, b.h, gdet.ok);
		if (gdet.info) {
			WideCharToMultiByte(CP_UTF8, 0, gdet.info, -1, u8, sizeof u8, NULL, NULL);
			fprintf(f, "%s\n", u8);
		}
		fprintf(f, "# files %d\n", gdet.nf);
		for (int i = 0; i < gdet.nt; i++) {
			WideCharToMultiByte(CP_UTF8, 0, gdet.t[i].name, -1, u8, sizeof u8, NULL, NULL);
			if (gdet.t[i].fi < 0) {
				fprintf(f, "tree %*s%s/\n", gdet.t[i].depth * 2, "", u8);
			} else {
				const GFile *g = &gdet.f[gdet.t[i].fi];
				fprintf(f, "tree %*s%c %s +%d -%d at %d %d (%s)\n", gdet.t[i].depth * 2, "", g->st, u8, g->add, g->del,
				        b.tx + b.tw / 2, b.ty + i * b.linh + b.linh / 2, g->path);
			}
		}
	}
	/* the agents of the followed AI session: state is 動いている / 済み / 失敗 */
	{
		long long now = (long long)time(NULL);
		WideCharToMultiByte(CP_UTF8, 0, memo.path, -1, u8, sizeof u8, NULL, NULL);
		fprintf(f, "memo-log %s %s\n", memo.who == 1 ? "claude" : memo.who == 2 ? "codex" : "none", u8);
		fprintf(f, "# agents %s %d\n", ag.who == 1 ? "claude" : ag.who == 2 ? "codex" : "none", ag.n);
		for (int i = 0; i < ag.n; i++) {
			const Agent *a = &ag.a[i];
			WCHAR el[24];
			char el8[48];
			fmtelapsed((a->end ? a->end : now) - a->start, el, 24);
			WideCharToMultiByte(CP_UTF8, 0, el, -1, el8, sizeof el8, NULL, NULL);
			fprintf(f, "agent %s %s %s %s id=%s\n", a->state == 0 ? "動いている" : a->state == 1 ? "済み" : "失敗", a->kind, el8,
			        a->desc, a->id);
		}
	}
	fprintf(f, "# diff\n");
	writescreen(f, diffp->t);
	fprintf(f, "# diff text (the whole output without colors, at most 400 lines)\n");
	if (difftext) {
		int lines = 0;
		for (size_t i = 0; i < difflen && lines < 400; i++) {
			unsigned char c = (unsigned char)difftext[i];
			if (c == 0x1b) { /* skip ESC [ ... final byte */
				if (i + 1 < difflen && difftext[i + 1] == '[') {
					i += 2;
					while (i < difflen && !((unsigned char)difftext[i] >= 0x40 && (unsigned char)difftext[i] <= 0x7e)) i++;
				}
				continue;
			}
			if (c == '\r') continue;
			if (c == '\n') lines++;
			fputc(c, f);
		}
		fputc('\n', f);
	}
	fclose(f);
	MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

/* a new list (or a reason there is none) from the `git log` and `git status` output */
static void graph_done(GitRes *res)
{
	graph_busy = 0;
	if (res->gen != graph_gen) { /* the folder changed while git ran: drop it and look again */
		gitres_free(res);
		graph_refresh();
		return;
	}
	int cap = 1, n = 0, cols = 0;
	GitCommit *cm = NULL;
	GraphRow *rw = NULL;
	for (const char *p = res->buf; p && *p; p++) if (*p == '\n' && cap < 1000) cap++;
	if (res->buf && res->len) {
		cm = malloc((size_t)cap * sizeof *cm);
		rw = malloc((size_t)cap * sizeof *rw);
	}
	if (cm && rw) {
		const char *s = res->buf, *e = s + res->len;
		while (s < e && n < cap) {
			const char *nl = memchr(s, '\n', (size_t)(e - s));
			size_t k = nl ? (size_t)(nl - s) : (size_t)(e - s);
			char line[2048];
			if (k >= sizeof line) k = sizeof line - 1;
			memcpy(line, s, k);
			line[k] = 0;
			if (side_git_commit(line, &cm[n])) n++;
			if (!nl) break;
			s = nl + 1;
		}
	}
	if (n > 0) {
		cols = side_graph_layout(cm, n, rw);
	} else {
		/* nothing to draw: say why (git's own message when it printed one) */
		char first[300] = "";
		if (res->buf) {
			const char *s = res->buf;
			while (*s == '\n' || *s == '\r') s++;
			size_t k = strcspn(s, "\r\n");
			if (k >= sizeof first) k = sizeof first - 1;
			memcpy(first, s, k);
			first[k] = 0;
		}
		if (!res->ok) wcscpy(gmsg, L"git が見つかりません（PATH を確かめてください）");
		else if (first[0]) u2w(first, gmsg, 400);
		else wcscpy(gmsg, L"コミットがまだありません");
		free(cm); free(rw);
		cm = NULL; rw = NULL;
	}
	free(gcm); free(grw);
	gcm = cm;
	grw = rw;
	gn = n;
	gcols = cols;
	if (res->buf2) {
		parse_status(res->buf2, res->len2);
	} else {
		free(gunf);
		gunf = NULL;
		gunc = 0;
	}
	if (gsel[0] == '*') { /* the open uncommitted band follows the list */
		if (gunc > 0) detail_uncommitted(); else { gsel[0] = 0; gdet_clear(); }
	}
	gitres_free(res);
	graph_clamp();
	graph_redraw();
	dump_side();
	graph_refresh(); /* something may have changed while git ran */
}

static void diff_done(GitRes *res)
{
	if (res->gen != diff_gen) { gitres_free(res); return; }
	free(difftext);
	difftext = res->buf && res->len ? res->buf : NULL;
	difflen = difftext ? res->len : 0;
	if (difftext) res->buf = NULL;
	else diffmsg = res->ok ? "(差分がありません)" : "git が見つかりません";
	gitres_free(res);
	if (diffp) { diff_fill(diffp->t->cols, diffp->t->rows); schedule(); }
	dump_side();
}

/* show a file's diff in the lower part of the tab */
static void diff_start(int mode, const char *hash, const char *path)
{
	GitJob *j = calloc(1, sizeof *j);
	if (!j) return;
	wcscpy(j->dir, side.dir);
	snprintf(j->hash, sizeof j->hash, "%s", hash);
	snprintf(j->path, sizeof j->path, "%s", path);
	j->mode = mode;
	j->gen = ++diff_gen;
	free(difftext);
	difftext = NULL;
	difflen = 0;
	diffmsg = "読み込み中…";
	diff_fill(diffp->t->cols, diffp->t->rows);
	schedule();
	HANDLE th = CreateThread(NULL, 0, diff_thread, j, 0, NULL);
	if (th) {
		CloseHandle(th);
	} else {
		free(j);
		diffmsg = "git を動かせませんでした";
		diff_fill(diffp->t->cols, diffp->t->rows);
	}
}

static void graph_close_diff(void)
{
	if (!gdiff_open) return;
	gdiff_open = 0;
	diff_gen++;
	relayout();
}

/* open (hash) or close ("") the details band of a row */
static void graph_select(const char *hash)
{
	graph_close_diff();
	snprintf(gsel, sizeof gsel, "%s", hash);
	gdet_clear();
	detail_gen++;
	if (hash[0] == '*') {
		detail_uncommitted();
	} else if (hash[0]) {
		GitJob *j = calloc(1, sizeof *j);
		snprintf(gdet.hash, sizeof gdet.hash, "%s", hash);
		if (j) {
			wcscpy(j->dir, side.dir);
			snprintf(j->hash, sizeof j->hash, "%s", hash);
			j->gen = detail_gen;
			HANDLE th = CreateThread(NULL, 0, detail_thread, j, 0, NULL);
			if (th) CloseHandle(th); else free(j);
		}
	}
	/* keep the row and its band in view */
	GLay L;
	glay(&L);
	int ke = gselrow(), rh = growh();
	if (ke >= 0) {
		int top = ke * rh, bottom = top + rh + gbandh(&L), view = L.h - rh;
		if (bottom - gscroll > view) gscroll = bottom - view < top ? bottom - view : top;
		if (top < gscroll) gscroll = top;
	}
	graph_clamp();
	graph_redraw();
	dump_side();
}

static void diff_open(const GFile *f)
{
	snprintf(gdiff_path, sizeof gdiff_path, "%s", f->path);
	gdiff_open = 1;
	relayout(); /* the table shrinks, the diff takes the lower part */
	diff_start(gsel[0] == '*' ? (f->untracked ? 2 : 1) : 0, gsel[0] == '*' ? "" : gsel, f->path);
	graph_redraw();
	dump_side();
}

static void graph_click(int px, int py)
{
	if (py < grect.top + growh()) return; /* the header row */
	int fi = graph_filehit(px, py);
	if (fi >= 0) { diff_open(&gdet.f[fi]); return; }
	int k = graph_hit(px, py), off = gunc > 0;
	if (k < 0) return;
	const char *h = k < off ? "*" : gcm[k - off].hash;
	graph_select(strcmp(gsel, h) ? h : "");
}

/* mouse in the table: hover, clicks. Returns 1 when the point is in the table (the click is used up) */
static int graph_mouse(UINT msg, int px, int py)
{
	POINT pt = { px, py };
	if (!rvis || rtab != 2) return 0;
	int in = PtInRect(&grect, pt);
	if (msg == WM_MOUSEMOVE) {
		int k = in ? graph_hit(px, py) : -1;
		if (k != ghover) { ghover = k; graph_redraw(); }
		return in;
	}
	if (!in) return 0;
	if (msg == WM_LBUTTONDOWN) { gfocus = 1; graph_click(px, py); }
	return 1;
}

/* Esc: close the diff, then the band; only when the last click was in the graph (other Esc go to the shell) */
static int graph_escape(void)
{
	if (!gfocus || !rvis || rtab != 2) return 0;
	if (gdiff_open) { graph_close_diff(); graph_redraw(); dump_side(); return 1; }
	if (gsel[0]) { graph_select(""); return 1; }
	return 0;
}

static void graph_scroll(int dy)
{
	int old = gscroll;
	gscroll += dy;
	graph_clamp();
	if (gscroll != old) { graph_redraw(); dump_side(); }
}

/* ---- the watcher: any change under the git dirs wakes the window, which compares signatures ---- */

typedef struct { WCHAR dir[2][MAX_PATH]; int n; HANDLE stop; } WatchJob;
static struct { HANDLE th, stop; WCHAR gd[MAX_PATH], cm[MAX_PATH]; } watch;

static DWORD WINAPI watch_thread(LPVOID arg)
{
	WatchJob *w = arg;
	HANDLE h[3];
	int n = 0;
	for (int i = 0; i < w->n; i++) {
		HANDLE c = FindFirstChangeNotificationW(w->dir[i], TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
		                                                           FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
		if (c != INVALID_HANDLE_VALUE) h[n++] = c;
	}
	h[n] = w->stop;
	while (n > 0) {
		DWORD r = WaitForMultipleObjects((DWORD)n + 1, h, FALSE, INFINITE);
		if (r >= WAIT_OBJECT_0 + (DWORD)n) break; /* stop (or an error) */
		if (WaitForSingleObject(w->stop, 300) == WAIT_OBJECT_0) break; /* git writes a ref in several steps: let them finish */
		for (int i = 0; i < n; i++) FindNextChangeNotification(h[i]);
		PostMessageW(hwnd, WM_GITCHG, 0, 0);
	}
	for (int i = 0; i < n; i++) FindCloseChangeNotification(h[i]);
	free(w);
	return 0;
}

static void watch_stop(void)
{
	if (!watch.th) return;
	SetEvent(watch.stop);
	WaitForSingleObject(watch.th, 2000);
	CloseHandle(watch.th);
	CloseHandle(watch.stop);
	watch.th = watch.stop = NULL;
}

static void watch_start(void)
{
	watch_stop();
	wcscpy(watch.gd, side.gitdir);
	wcscpy(watch.cm, side.common);
	if (!side.gitdir[0]) return;
	WatchJob *w = calloc(1, sizeof *w);
	if (!w) return;
	wcscpy(w->dir[w->n++], side.gitdir);
	if (side.common[0] && _wcsicmp(side.common, side.gitdir)) wcscpy(w->dir[w->n++], side.common);
	watch.stop = CreateEventW(NULL, TRUE, FALSE, NULL);
	w->stop = watch.stop;
	if (watch.stop) watch.th = CreateThread(NULL, 0, watch_thread, w, 0, NULL);
	if (!watch.th) {
		free(w);
		if (watch.stop) CloseHandle(watch.stop);
		watch.stop = NULL;
	}
}

/* ---- signature: changes when a commit, checkout, branch, tag or fetch touches the repository ---- */

static unsigned long long fnv(unsigned long long h, unsigned long long v) { return (h ^ v) * 1099511628211ULL; }

static unsigned long long file_sig(unsigned long long h, const WCHAR *dir, const WCHAR *name)
{
	WCHAR p[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA a;
	if (!dir[0]) return h;
	_snwprintf(p, MAX_PATH, L"%ls\\%ls", dir, name);
	p[MAX_PATH - 1] = 0;
	if (!GetFileAttributesExW(p, GetFileExInfoStandard, &a)) return fnv(h, 0);
	h = fnv(h, ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime);
	return fnv(h, ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow);
}

/* every file and folder under dir (names, times, sizes): refs\heads\feat\x is as visible as refs\heads\main */
static unsigned long long tree_sig(unsigned long long h, const WCHAR *dir, int depth)
{
	WCHAR q[MAX_PATH];
	WIN32_FIND_DATAW fd;
	_snwprintf(q, MAX_PATH, L"%ls\\*", dir);
	q[MAX_PATH - 1] = 0;
	HANDLE f = FindFirstFileW(q, &fd);
	if (f == INVALID_HANDLE_VALUE) return fnv(h, 1);
	do {
		if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
		for (const WCHAR *c = fd.cFileName; *c; c++) h = fnv(h, *c);
		h = fnv(h, ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime);
		h = fnv(h, ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
		if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && depth < 10) {
			WCHAR sub[MAX_PATH];
			_snwprintf(sub, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
			sub[MAX_PATH - 1] = 0;
			h = tree_sig(h, sub, depth + 1);
		}
	} while (FindNextFileW(f, &fd));
	FindClose(f);
	return h;
}

static unsigned long long graph_signature(void)
{
	unsigned long long h = 14695981039346656037ULL;
	WCHAR refs[MAX_PATH];
	h = file_sig(h, side.gitdir, L"HEAD");
	h = file_sig(h, side.gitdir, L"index"); /* git add / commit / checkout change what "Uncommitted Changes" counts */
	h = file_sig(h, side.gitdir, L"logs\\HEAD");
	h = file_sig(h, side.gitdir, L"FETCH_HEAD");
	h = file_sig(h, side.gitdir, L"ORIG_HEAD");
	h = file_sig(h, side.common, L"packed-refs");
	h = file_sig(h, side.common, L"FETCH_HEAD");
	h = file_sig(h, side.common, L"ORIG_HEAD");
	_snwprintf(refs, MAX_PATH, L"%ls\\refs", side.common);
	refs[MAX_PATH - 1] = 0;
	return tree_sig(h, refs, 0);
}

static void graph_refresh(void)
{
	if (graph_busy || !diffp) return;
	if (!side.gitdir[0]) load_repo(); /* a repository may have appeared here (git init) */
	if (wcscmp(watch.gd, side.gitdir) || wcscmp(watch.cm, side.common)) watch_start();
	unsigned long long sig = side.gitdir[0] ? graph_signature() : 2; /* 2: not a repository */
	if (sig == graph_sig) return;
	graph_sig = sig;
	if (!side.gitdir[0]) {
		free(gcm); free(grw); free(gunf);
		gcm = NULL; grw = NULL; gunf = NULL; gn = gcols = gunc = 0;
		_snwprintf(gmsg, 400, L"ここは git のリポジトリではありません。\n%ls\n\nシェルで cd すると、そのフォルダのグラフが出ます。", side.dir);
		gmsg[399] = 0;
		graph_redraw();
		dump_side();
		return;
	}
	GitJob *j = calloc(1, sizeof *j);
	if (!j) return;
	wcscpy(j->dir, side.dir);
	j->gen = graph_gen;
	graph_busy = 1;
	HANDLE th = CreateThread(NULL, 0, graph_thread, j, 0, NULL);
	if (th) {
		CloseHandle(th);
	} else {
		graph_busy = 0;
		free(j);
	}
}

/* the folder changed: forget the old list, and read the new one at the next check */
static void graph_reset(void)
{
	graph_gen++;
	graph_sig = 1;
	free(gcm); free(grw); free(gunf);
	gcm = NULL; grw = NULL; gunf = NULL; gn = gcols = gunc = gscroll = 0;
	gsel[0] = 0;
	ghover = -1;
	gdet_clear();
	detail_gen++;
	wcscpy(gmsg, L"読み込み中…");
	free(difftext);
	difftext = NULL;
	difflen = 0;
	diff_gen++;
	diffmsg = "";
	if (gdiff_open) { gdiff_open = 0; relayout(); }
	if (diffp) diff_fill(diffp->t->cols, diffp->t->rows);
}

/* ---------- AI memo: follow the newest Claude Code / Codex session log of this folder ---------- */

/* give a memo pane a fresh, empty terminal of its current size */
static void memo_term(Pane *p, const char *init)
{
	Term *t = term_new(p->t->cols, p->t->rows, 5000, ttywrite, p);
	if (!t) return;
	term_set_colors(t, cfg.c, cfg.fg, cfg.bg, cfg.cursor);
	term_set_selection_color(t, cfg.sel);
	term_write(t, init, strlen(init));
	if (selp == p) { selp = NULL; selecting = 0; }
	term_free(p->t);
	p->t = t;
	term_dirty_all(t);
	p->lastcy = -1;
}

static void memo_clear(void)
{
	memo_term(thinkp, "\033[?25l");        /* thoughts wrap */
	memo_term(toolp, "\033[?25l\033[?7l"); /* one line per tool, cut at the width */
	memo.any = 0;
}

/* text from a log: newlines stay, other control characters (escape sequences too) become spaces */
static void memo_put(Term *t, const char *s)
{
	char buf[1024];
	size_t k = 0;
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '\r') continue;
		if (c == '\n') { buf[k++] = '\r'; buf[k++] = '\n'; }
		else buf[k++] = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
		if (k >= sizeof buf - 2) { term_write(t, buf, k); k = 0; }
	}
	if (k) term_write(t, buf, k);
}

static void clean(char *dst, const char *src, size_t n)
{
	size_t k = 0;
	for (; *src && k + 1 < n; src++) dst[k++] = ((unsigned char)*src < 0x20 || *src == 0x7f) ? ' ' : *src;
	dst[k] = 0;
}

static void memo_emit(void *ud, int kind, long long when, const char *name, const char *text)
{
	char tm[16] = "--:--";
	(void)ud;
	if (when > 0) {
		time_t tt = (time_t)when;
		struct tm *l = localtime(&tt);
		if (l) snprintf(tm, sizeof tm, "%02d:%02d", l->tm_hour, l->tm_min);
	}
	if (kind == MEMO_THINK || kind == MEMO_TEXT) {
		Term *t = thinkp->t;
		char head[64];
		snprintf(head, sizeof head, "%s\033[90m%s%s\033[0m\r\n", memo.any ? "\r\n" : "", tm,
		         kind == MEMO_TEXT ? " 発言" : "");
		term_write(t, head, strlen(head));
		if (kind == MEMO_TEXT) term_write(t, "\033[36m", 5);
		memo_put(t, text);
		term_write(t, "\033[0m\r\n", 6);
		memo.any = 1;
	} else {
		Term *t = toolp->t;
		char nm[48], tg[256], line[400];
		clean(nm, name, sizeof nm);
		clean(tg, text, sizeof tg);
		if (kind == MEMO_TOOL) snprintf(line, sizeof line, "\033[90m%s\033[0m \033[33m%s\033[0m %s", tm, nm, tg);
		else if (!strcmp(nm, "?")) snprintf(line, sizeof line, "\033[90m%s\033[0m \033[31m✗ 失敗\033[0m", tm); /* called before we started reading */
		else snprintf(line, sizeof line, "\033[90m%s\033[0m \033[31m✗ %s 失敗\033[0m", tm, nm);
		cutline(t, line, strlen(line), t->cols);
		term_write(t, "\r\n", 2);
	}
	schedule();
}

/* take new bytes of the log; complete lines go to the parser */
static void memo_feed(const char *b, size_t n)
{
	if (memo.skip) { /* started in the middle of a line */
		const char *nl = memchr(b, '\n', n);
		if (!nl) return;
		n -= (size_t)(nl + 1 - b);
		b = nl + 1;
		memo.skip = 0;
	}
	if (memo.plen + n > (64u << 20)) memo.plen = 0; /* a runaway line: drop it */
	char *np = realloc(memo.part, memo.plen + n + 1);
	if (!np) return;
	memo.part = np;
	memcpy(np + memo.plen, b, n);
	memo.plen += n;
	np[memo.plen] = 0;
	char *s = np, *e = np + memo.plen, *nl;
	while ((nl = memchr(s, '\n', (size_t)(e - s))) != NULL) {
		*nl = 0;
		side_memo_line(s, &memo.st, memo_emit, NULL);
		s = nl + 1;
	}
	memo.plen = (size_t)(e - s);
	memmove(np, s, memo.plen);
	np[memo.plen] = 0;
}

static void ag_poll(void);
static void ag_reset(int who);
static void ag_scan_codex(void);
static void left_redraw(void);

/* read what has been added to the log since the last time */
static void memo_poll(void)
{
	if (!memo.who) return;
	HANDLE f = CreateFileW(memo.path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return;
	LARGE_INTEGER sz;
	FILETIME ft;
	if (GetFileSizeEx(f, &sz)) {
		if (sz.QuadPart < memo.off) { /* rewritten: start over */
			memo.off = 0; memo.plen = 0; memo.skip = 0;
			memset(&memo.st, 0, sizeof memo.st);
			memo_clear();
		}
		LARGE_INTEGER o;
		o.QuadPart = memo.off;
		long long left = sz.QuadPart - memo.off;
		if (left > (8 << 20)) left = 8 << 20; /* the rest next time */
		char *b = left > 0 && SetFilePointerEx(f, o, NULL, FILE_BEGIN) ? malloc(65536) : NULL;
		while (b && left > 0) {
			DWORD got = 0, want = left > 65536 ? 65536 : (DWORD)left;
			if (!ReadFile(f, b, want, &got, NULL) || !got) break;
			memo_feed(b, got);
			memo.off += got;
			left -= got;
		}
		free(b);
	}
	if (GetFileTime(f, NULL, NULL, &ft)) memo.mtime = ft2unix(ft);
	CloseHandle(f);
	ag_poll(); /* the agents, from the same log */
}

/* where to start reading so that the recent part of the log is shown: back from the end until
 * there are enough lines. A single line can be megabytes (an image read by the AI), so a fixed
 * distance from the end could land inside one line and show nothing */
static long long memo_start(const WCHAR *path)
{
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	LARGE_INTEGER sz;
	long long pos = 0;
	if (f == INVALID_HANDLE_VALUE) return 0;
	if (GetFileSizeEx(f, &sz)) {
		char *b = malloc(65536);
		int lines = 0;
		pos = sz.QuadPart;
		while (b && pos > 0 && lines < 300 && sz.QuadPart - pos < (16 << 20)) {
			DWORD want = pos > 65536 ? 65536 : (DWORD)pos, got = 0;
			LARGE_INTEGER o;
			o.QuadPart = pos - want;
			if (!SetFilePointerEx(f, o, NULL, FILE_BEGIN) || !ReadFile(f, b, want, &got, NULL) || got != want) break;
			pos -= want;
			for (DWORD i = 0; i < got; i++) lines += b[i] == '\n';
		}
		free(b);
	}
	CloseHandle(f);
	return pos;
}

static void memo_open(const WCHAR *path, int who)
{
	wcscpy(memo.path, path);
	memo.who = who;
	memset(&memo.st, 0, sizeof memo.st);
	memo.plen = 0;
	memo_clear();
	memo.off = memo_start(path); /* the recent part only */
	memo.skip = memo.off > 0;
	ag_reset(who);               /* the agents come from the whole log */
	memo_poll();
	if (who == 2) ag_scan_codex();
	left_redraw();
	dump_side();
}

/* "C:/Users/a/" -> "c:\users\a" for comparing folders */
static void normdir(WCHAR *s)
{
	size_t n;
	for (WCHAR *c = s; *c; c++) *c = *c == L'/' ? L'\\' : towlower(*c);
	while ((n = wcslen(s)) > 3 && s[n - 1] == L'\\') s[n - 1] = 0;
}

/* What a Codex log says about itself (its first line, session_meta), cached by file name: the folder, and whether it is a
 * sub-agent's session (then of which parent). It never changes, but the folder we look for does when the shell moves */
typedef struct {
	WCHAR name[128], dir[MAX_PATH]; /* dir: the folder the session ran in, normalized */
	int child, done;                /* child: a sub-agent's session; done: its task_complete was seen */
	char parent[72], role[40], nick[40], path[96];
	long long start;                /* when the file was created, unix seconds */
} CxInfo;
#define NCX 400

static CxInfo *cx_info(const WCHAR *path, const WCHAR *name)
{
	static CxInfo cx[NCX], unknown;
	static int next;
	char cwd[MAX_PATH];
	CodexChild ch;
	for (int i = 0; i < NCX; i++)
		if (cx[i].name[0] && !wcscmp(cx[i].name, name)) return &cx[i];
	memset(&unknown, 0, sizeof unknown);
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return &unknown;
	char *b = malloc(65537);
	DWORD got = 0;
	FILETIME created;
	int ok = 0;
	/* the session_meta line is the first one: read the head of the file */
	if (b && ReadFile(f, b, 65536, &got, NULL)) {
		b[got] = 0;
		if (side_codex_cwd(b, cwd, sizeof cwd)) {
			ok = 1;
			u2w(cwd, unknown.dir, MAX_PATH);
			normdir(unknown.dir);
			if (side_codex_child(b, &ch) && ch.child) {
				unknown.child = 1;
				snprintf(unknown.parent, sizeof unknown.parent, "%s", ch.parent);
				snprintf(unknown.role, sizeof unknown.role, "%s", ch.role);
				snprintf(unknown.nick, sizeof unknown.nick, "%s", ch.nick);
				snprintf(unknown.path, sizeof unknown.path, "%s", ch.path);
			}
			if (GetFileTime(f, &created, NULL, NULL)) unknown.start = ft2unix(created);
		}
	}
	free(b);
	CloseHandle(f);
	if (!ok) { memset(&unknown, 0, sizeof unknown); return &unknown; } /* not written yet: look again next time */
	wcsncpy(unknown.name, name, 127);
	cx[next] = unknown;
	CxInfo *r = &cx[next];
	next = (next + 1) % NCX;
	return r;
}

/* is the Codex log at path a session of the user in this folder? A sub-agent's session never is: the AI memo
 * must not hop onto it */
static int codex_here(const WCHAR *path, const WCHAR *name)
{
	WCHAR here_d[MAX_PATH];
	wcscpy(here_d, side.dir);
	normdir(here_d);
	CxInfo *c = cx_info(path, name);
	return c->dir[0] && !c->child && !wcscmp(c->dir, here_d);
}

/* "rollout-2026-11-27T13-52-23-01a21b53-2174-7040-a9cf-8709508a0012.jsonl" -> the thread id at the end */
static int cx_id(const WCHAR *name, char *out)
{
	size_t n = wcslen(name);
	if (n < 6 + 36) return 0;
	for (int i = 0; i < 36; i++) {
		WCHAR c = name[n - 6 - 36 + i];
		if (c > 127) return 0;
		out[i] = (char)c;
	}
	out[36] = 0;
	return 1;
}

/* ---------- the agents (係): who the followed AI started, and whether they are still running ---------- */

/* A second reader of the same log, from the very start of the file (an agent may have begun long before the part the
 * AI memo shows). Claude: Agent tool calls, and the end as a task-notification (or a foreground agent's result).
 * Codex: the sub-agents' own session logs, found by parent_thread_id (ag_scan_codex) */
static struct { long long off; char *part; size_t plen; MemoState st; } agr;

static void left_redraw(void)
{
	if (!memdc || mx <= 0) return;
	drawleft(mx - divw());
	InvalidateRect(hwnd, NULL, FALSE);
}

static void ag_reset(int who)
{
	ag.n = 0;
	ag.who = who;
	free(agr.part);
	memset(&agr, 0, sizeof agr);
	agr.st.agents = 1;
}

static Agent *ag_find(const char *id)
{
	for (int i = 0; i < ag.n; i++)
		if (!strcmp(ag.a[i].id, id)) return &ag.a[i];
	return NULL;
}

/* add an agent (kept in the order they started); when full, the oldest finished one goes, else the oldest */
static Agent *ag_add(const char *id, const char *kind, const char *desc, long long start)
{
	Agent *a = ag_find(id);
	if (a) return a;
	if (ag.n == MAXAG) {
		int drop = 0;
		for (int i = 0; i < ag.n; i++)
			if (ag.a[i].state != 0) { drop = i; break; }
		memmove(&ag.a[drop], &ag.a[drop + 1], (size_t)(ag.n - drop - 1) * sizeof ag.a[0]);
		ag.n--;
	}
	if (start <= 0) start = (long long)time(NULL);
	int at = ag.n;
	while (at > 0 && ag.a[at - 1].start > start) at--;
	memmove(&ag.a[at + 1], &ag.a[at], (size_t)(ag.n - at) * sizeof ag.a[0]);
	a = &ag.a[at];
	memset(a, 0, sizeof *a);
	snprintf(a->id, sizeof a->id, "%s", id);
	snprintf(a->kind, sizeof a->kind, "%s", kind);
	clean(a->desc, desc, sizeof a->desc);
	a->start = start;
	ag.n++;
	return a;
}

static int ag_changed;

static void ag_emit(void *ud, int kind, long long when, const char *name, const char *text)
{
	(void)ud;
	if (ag.who != 1) return;
	if (kind == MEMO_AGENT) {
		char type[48];
		const char *sep = strstr(text, MEMO_SEP);
		size_t k = sep ? (size_t)(sep - text) : strlen(text);
		if (k >= sizeof type) k = sizeof type - 1;
		memcpy(type, text, k);
		type[k] = 0;
		ag_add(name, type, sep ? sep + strlen(MEMO_SEP) : "", when);
		ag_changed = 1;
	} else if (kind == MEMO_AGENT_DONE) {
		Agent *a = ag_find(name); /* an id of a background command is not one of ours */
		if (a) {
			a->state = !strcmp(text, "completed") ? 1 : 2;
			a->end = when > 0 ? when : (long long)time(NULL);
			ag_changed = 1;
		}
	}
}

static void ag_feed(const char *b, size_t n)
{
	if (agr.plen + n > (64u << 20)) agr.plen = 0; /* a runaway line: drop it */
	char *np = realloc(agr.part, agr.plen + n + 1);
	if (!np) return;
	agr.part = np;
	memcpy(np + agr.plen, b, n);
	agr.plen += n;
	np[agr.plen] = 0;
	char *s = np, *e = np + agr.plen, *nl;
	while ((nl = memchr(s, '\n', (size_t)(e - s))) != NULL) {
		*nl = 0;
		/* only the lines that can matter: agent calls, results (they carry a tool_use_id) and notifications */
		if (strstr(s, "\"Agent\"") || strstr(s, "\"Task\"") || strstr(s, "tool_use_id") || strstr(s, "task-notification"))
			side_memo_line(s, &agr.st, ag_emit, NULL);
		s = nl + 1;
	}
	agr.plen = (size_t)(e - s);
	memmove(np, s, agr.plen);
	np[agr.plen] = 0;
}

/* read what the followed Claude log has gained since the last time (the whole file the first time, 16 MB a call) */
static void ag_poll(void)
{
	if (ag.who != 1 || !memo.path[0]) return;
	HANDLE f = CreateFileW(memo.path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return;
	LARGE_INTEGER sz;
	if (GetFileSizeEx(f, &sz)) {
		if (sz.QuadPart < agr.off) ag_reset(ag.who); /* rewritten */
		LARGE_INTEGER o;
		o.QuadPart = agr.off;
		long long left = sz.QuadPart - agr.off;
		if (left > (16 << 20)) left = 16 << 20;
		char *b = left > 0 && SetFilePointerEx(f, o, NULL, FILE_BEGIN) ? malloc(65536) : NULL;
		while (b && left > 0) {
			DWORD got = 0, want = left > 65536 ? 65536 : (DWORD)left;
			if (!ReadFile(f, b, want, &got, NULL) || !got) break;
			ag_feed(b, got);
			agr.off += got;
			left -= got;
		}
		free(b);
	}
	CloseHandle(f);
	if (ag_changed) { ag_changed = 0; left_redraw(); dump_side(); }
}

/* Codex: the agents are the sub-agent sessions (today's and yesterday's logs) whose parent is the followed session */
static void ag_scan_codex(void)
{
	char pid[48];
	WCHAR root[MAX_PATH];
	const WCHAR *nm = wcsrchr(memo.path, L'\\');
	int changed = 0;
	if (ag.who != 2 || !nm || !cx_id(nm + 1, pid)) return;
	if (!homedir(L"CODEX_HOME", L".codex", root) || wcslen(root) > MAX_PATH - 64) return;
	wcscat(root, L"\\sessions");
	time_t now = time(NULL);
	for (int day = 0; day < 2; day++) {
		time_t tt = now - (time_t)day * 86400;
		struct tm *l = localtime(&tt);
		WCHAR dp[MAX_PATH], f[64][128];
		long long mt[64];
		if (!l) continue;
		_snwprintf(dp, MAX_PATH, L"%ls\\%04d\\%02d\\%02d", root, l->tm_year + 1900, l->tm_mon + 1, l->tm_mday);
		dp[MAX_PATH - 1] = 0;
		int nf = listdir(dp, L"*.jsonl", 0, f, mt, 64);
		for (int i = 0; i < nf; i++) {
			WCHAR fp[MAX_PATH];
			char tid[48];
			_snwprintf(fp, MAX_PATH, L"%ls\\%ls", dp, f[i]);
			fp[MAX_PATH - 1] = 0;
			CxInfo *c = cx_info(fp, f[i]);
			if (!c->child || strcmp(c->parent, pid) || !cx_id(f[i], tid)) continue;
			if (!c->done) { /* the end: task_complete is the last thing written */
				char *tail = slurp(fp, 65536, NULL);
				c->done = tail && side_codex_done(tail);
				free(tail);
			}
			const char *task = strrchr(c->path, '/');
			Agent *a = ag_find(tid);
			if (!a) { a = ag_add(tid, c->role[0] ? c->role : "agent", task ? task + 1 : c->nick, c->start); changed = 1; }
			int state = c->done ? 1 : 0;
			long long end = c->done ? mt[i] : 0;
			if (a->state != state || a->end != end) { a->state = state; a->end = end; changed = 1; }
			if (a->start == 0) a->start = c->start;
		}
	}
	if (changed || ag_changed) { ag_changed = 0; left_redraw(); dump_side(); }
}

/* every 0.7 s: the Codex children's state, the pulse of the yellow dots, the elapsed times */
static void ag_tick(void)
{
	int before = ag.n;
	if (ag.who == 2) ag_scan_codex();
	ag.phase ^= 1;
	if (ag.who && ag_running() > 0 && ag.n == before) left_redraw();
}

/* follow the newest log of this folder: Claude Code's or Codex's, whichever was written last */
static void memo_pick(void)
{
	WCHAR root[MAX_PATH], dir[MAX_PATH], best[MAX_PATH] = L"", f[8][128];
	long long mt[8], bt = -1;
	int bw = 0;

	/* Claude Code: ~/.claude/projects/<the folder, every character but a-z A-Z 0-9 as '-'>, newest .jsonl */
	if (homedir(L"CLAUDE_CONFIG_DIR", L".claude", root) && wcslen(root) + wcslen(side.dir) + 16 < MAX_PATH) {
		WCHAR m[MAX_PATH];
		size_t k = 0;
		for (const WCHAR *c = side.dir; *c; c++)
			m[k++] = ((*c >= L'a' && *c <= L'z') || (*c >= L'A' && *c <= L'Z') || (*c >= L'0' && *c <= L'9')) ? *c : L'-';
		m[k] = 0;
		_snwprintf(dir, MAX_PATH, L"%ls\\projects\\%ls", root, m);
		dir[MAX_PATH - 1] = 0;
		if (listdir(dir, L"*.jsonl", 0, f, mt, 1) == 1) {
			_snwprintf(best, MAX_PATH, L"%ls\\%ls", dir, f[0]);
			best[MAX_PATH - 1] = 0;
			bt = mt[0];
			bw = 1;
		}
	}

	/* Codex: sessions\YYYY\MM\DD\*.jsonl whose session_meta cwd is this folder (the last 3 days with logs) */
	if (homedir(L"CODEX_HOME", L".codex", root) && wcslen(root) < MAX_PATH - 64) {
		WCHAR y[1][128], m[2][128], d[3][128], yp[MAX_PATH], mp[MAX_PATH], dp[MAX_PATH], fp[MAX_PATH];
		int days = 0;
		wcscat(root, L"\\sessions");
		if (listdir(root, L"*", 1, y, NULL, 1) == 1) {
			_snwprintf(yp, MAX_PATH, L"%ls\\%ls", root, y[0]);
			int nm = listdir(yp, L"*", 1, m, NULL, 2);
			for (int im = 0; im < nm && days < 3; im++) {
				_snwprintf(mp, MAX_PATH, L"%ls\\%ls", yp, m[im]);
				int nd = listdir(mp, L"*", 1, d, NULL, 3);
				for (int id = 0; id < nd && days < 3; id++, days++) {
					_snwprintf(dp, MAX_PATH, L"%ls\\%ls", mp, d[id]);
					int nf = listdir(dp, L"*.jsonl", 0, f, mt, 8);
					for (int i = 0; i < nf; i++) {
						if (mt[i] <= bt) break; /* newest first: the rest are older than what we have */
						_snwprintf(fp, MAX_PATH, L"%ls\\%ls", dp, f[i]);
						fp[MAX_PATH - 1] = 0;
						if (codex_here(fp, f[i])) { wcscpy(best, fp); bt = mt[i]; bw = 2; break; }
					}
				}
			}
		}
	}

	if (bw && (bw != memo.who || wcscmp(best, memo.path))) {
		memo_open(best, bw);
		if (rvis && rtab == 1) { drawsides(); render(); }
	} else if (!bw && !memo.any) {
		memo.who = 0;
		memo.path[0] = 0;
		if (ag.who) { ag_reset(0); left_redraw(); }
		if (!thinkp->t->sb_len && thinkp->t->cy == 0 && thinkp->t->cx == 0)
			memo_put(thinkp->t, "このフォルダの Claude Code / Codex の記録は、まだありません");
	}
}

/* ---------- following the main shell's folder ---------- */

/* the shell moved to u8 (a Windows path): point the left column, the graph and the AI memo there */
static void setdir(const char *u8)
{
	WCHAR w[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
	u2w(u8, w, MAX_PATH);
	DWORD at = GetFileAttributesW(w);
	if (!w[0] || at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) return;
	wcscpy(a, w);
	wcscpy(b, side.dir);
	normdir(a);
	normdir(b);
	if (!wcscmp(a, b)) return;
	wcscpy(side.dir, w);
	load_side();
	graph_reset(); /* forget the old folder's list; the next check runs git in the new folder */
	graph_refresh();
	memo.who = 0;  /* forget the old folder's log, then look for this one's */
	memo.path[0] = 0;
	ag_reset(0);
	memo_clear();
	memo_pick();
	drawsides();
	schedule();
}

/* the main shell tells where it is through OSC 7 / OSC 9;9, or (Git Bash) through its title */
static void follow_shell(void)
{
	Term *m = mainp->t;
	char p[MAX_PATH * 3];
	if (m->cwd_changed) {
		m->cwd_changed = 0;
		if (side_osc_cwd(m->cwd, p, sizeof p)) setdir(p);
	}
	if (m->title_changed) {
		m->title_changed = 0;
		settitle();
		if (side_title_cwd(m->title, p, sizeof p)) setdir(p);
	}
}

/* Claude Code running under the main shell does not tell the terminal when it moves (/cd, or the
 * folder it was started in after the shell's last prompt), but it writes where it is to
 * ~/.claude/sessions/<pid>.json. While one runs there, follow that "cwd". When it ends, the shell's
 * next prompt sets the title again and follow_shell takes over. */
static void follow_claude(void)
{
	if (!mainp || !mainp->pty || mainp->dead || !mainp->proc) return;
	DWORD shell = GetProcessId(mainp->proc);
	if (!shell) return;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) return;
	enum { MAXP = 4096 };
	static DWORD pid[MAXP], ppid[MAXP];
	static unsigned char isclaude[MAXP];
	int n = 0;
	PROCESSENTRY32W pe;
	pe.dwSize = sizeof pe;
	for (BOOL ok = Process32FirstW(snap, &pe); ok && n < MAXP; ok = Process32NextW(snap, &pe)) {
		pid[n] = pe.th32ProcessID;
		ppid[n] = pe.th32ParentProcessID;
		isclaude[n] = !_wcsicmp(pe.szExeFile, L"claude.exe");
		n++;
	}
	CloseHandle(snap);

	DWORD found = 0;
	for (int i = 0; i < n && !found; i++) {
		if (!isclaude[i]) continue;
		DWORD up = ppid[i];
		for (int depth = 0; depth < 12 && up; depth++) { /* is the main shell an ancestor? */
			if (up == shell) { found = pid[i]; break; }
			int j = 0;
			while (j < n && pid[j] != up) j++;
			if (j == n || ppid[j] == up) break;
			up = ppid[j];
		}
	}
	if (!found) return;

	WCHAR path[MAX_PATH];
	if (!homedir(L"CLAUDE_CONFIG_DIR", L".claude", path) || wcslen(path) + 32 >= MAX_PATH) return;
	_snwprintf(path + wcslen(path), 32, L"\\sessions\\%lu.json", (unsigned long)found);
	path[MAX_PATH - 1] = 0;
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
	                       NULL, OPEN_EXISTING, 0, NULL);
	if (f == INVALID_HANDLE_VALUE) return;
	char buf[16384];
	DWORD got = 0;
	BOOL rd = ReadFile(f, buf, sizeof buf - 1, &got, NULL);
	CloseHandle(f);
	if (!rd || !got) return;
	buf[got] = 0;
	char cwd[MAX_PATH * 3];
	if (side_claude_session_cwd(buf, cwd, sizeof cwd)) setdir(cwd); /* setdir ignores the same folder */
}

/* another nterm window, in the folder the shell is in now */
static void newwindow(void)
{
	WCHAR exe[MAX_PATH];
	DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (!n || n >= MAX_PATH) return;
	WCHAR cmd[MAX_PATH + 2];
	_snwprintf(cmd, MAX_PATH + 2, L"\"%ls\"", exe);
	cmd[MAX_PATH + 1] = 0;
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof si);
	si.cb = sizeof si;
	if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, side.dir[0] ? side.dir : NULL, &si, &pi)) {
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
	}
}

/* ---------- clipboard ---------- */

static void copy_sel(Term *t)
{
	char *s = term_sel_text(t);
	if (!s) return;
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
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
			resetblink();
			term_paste(T, s, strlen(s));
		}
		free(s);
		GlobalUnlock(h);
	}
	CloseClipboard();
}

/* Ctrl+click: open the http(s) URL under the mouse */
static void open_url(Term *t, int x, int y)
{
	static char line[1024];
	static int pos[1024];
	int n, k = 0;
	const Cell *l = term_line(t, y, &n);
	for (int i = 0; i < n && k < 1023; i++) {
		if (l[i].attr & A_WDUMMY) continue;
		uint32_t c = l[i].cp;
		line[k] = (c > ' ' && c < 127) ? (char)c : ' ';
		pos[k++] = i;
	}
	line[k] = 0;
	for (char *p = line; (p = strstr(p, "http")) != NULL; p++) {
		if (strncmp(p, "http://", 7) && strncmp(p, "https://", 8)) continue;
		int a = (int)(p - line), b = a;
		while (b < k && line[b] != ' ' && !strchr("\"'<>`", line[b])) b++;
		while (b > a && strchr(".,;:)]}", line[b - 1])) b--;
		if (b > a && x >= pos[a] && x <= pos[b - 1]) {
			WCHAR url[1024];
			int m = 0;
			for (int i = a; i < b; i++) url[m++] = (WCHAR)line[i];
			url[m] = 0;
			ShellExecuteW(hwnd, L"open", url, NULL, NULL, SW_SHOWNORMAL);
			return;
		}
	}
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
	if (!mainp) return 0;
	if (vk == VK_ESCAPE && mods == 0 && graph_escape()) return 1; /* the graph's band / diff, after a click there */
	if (vk == VK_F4 && mods == TM_ALT) return 0; /* let Alt+F4 close the window */
	/* like Windows Terminal / PowerShell: Ctrl+C copies while text is selected (otherwise it is ^C), Ctrl+V pastes */
	if (mods == TM_CTRL && vk == 'C' && selp && selp->t->sel) {
		copy_sel(selp->t);
		term_sel_clear(selp->t);
		schedule();
		return 1;
	}
	if (mods == TM_CTRL && vk == 'V') { paste_clip(); return 1; }
	if (mods == (TM_CTRL | TM_SHIFT)) {
		switch (vk) {
		case 'C': copy_sel(selp ? selp->t : T); return 1;
		case 'V': paste_clip(); return 1;
		case VK_RIGHT: /* to the right terminal */
			if (rvis) { settab(0); setfocus(rtermp); }
			return 1;
		case VK_LEFT: setfocus(edp ? edp : mainp); return 1; /* the middle: the editor while it is open */
		}
	}
	if (focusp->dead) { /* the right terminal's shell has exited: Enter starts it again */
		if (vk == VK_RETURN && spawn(focusp, cfg.sideshell, NULL)) say(focusp, "\r\n");
		return 1;
	}
	if (mods == TM_CTRL) {
		switch (vk) {
		case VK_OEM_PLUS: case VK_ADD: setfontsize(fontsize + 1); return 1;
		case VK_OEM_MINUS: case VK_SUBTRACT: setfontsize(fontsize - 1); return 1;
		case '0': case VK_NUMPAD0: setfontsize(cfg.size); return 1;
		}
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
	if (k) { resetblink(); term_key(T, k, mods); return 1; }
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
	if (!mainp) return;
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

/* the visible pane under (px, py) */
static Pane *paneat(int px, int py)
{
	Pane *ps[NPANES] = { mainp, rtermp, diffp, thinkp, toolp, edp };
	for (int i = 0; i < NPANES; i++) {
		Pane *p = ps[i];
		if (visible(p) && px >= p->x && px < p->x + p->w && py >= p->y && py < p->y + p->h) return p;
	}
	return NULL;
}

/* which divider is under px: 1 left, 2 right, 0 none */
static int ondivider(int px)
{
	int hit = MulDiv(4, dpi, 96), rx = mx + mw;
	if (px >= mx - hit - divw() && px <= mx + hit) return 1;
	if (px >= rx - hit && px <= rx + divw() + hit) return 2;
	return 0;
}

static void dragdivider(int px)
{
	int pm = ww > 0 ? MulDiv(px, 1000, ww) : 0;
	if (pm < 0) pm = 0;
	if (pm > 1000) pm = 1000;
	if (dragging == 1) lay_l = pm > 450 ? 450 : pm;
	else lay_r = 1000 - pm > 450 ? 450 : 1000 - pm;
	relayout();
}

static void mouse(UINT msg, WPARAM wp, LPARAM lp)
{
	int px = (short)LOWORD(lp), py = (short)HIWORD(lp);
	if (dragging) {
		if (msg == WM_MOUSEMOVE) dragdivider(px);
		else if (msg == WM_LBUTTONUP) { dragging = 0; ReleaseCapture(); }
		return;
	}
	POINT pt = { px, py };
	if (!selecting && PtInRect(&newbtn, pt)) {
		if (msg == WM_LBUTTONUP) newwindow();
		return;
	}
	if (msg == WM_LBUTTONDOWN && !selecting && (dragging = ondivider(px))) { SetCapture(hwnd); return; }
	int ti = tabat(px, py);
	if (ti >= 0 && !selecting) {
		if (msg == WM_LBUTTONDOWN) { settab(ti); if (ti == 0) setfocus(rtermp); }
		return;
	}
	if (msg == WM_LBUTTONDOWN) gfocus = 0;
	if (!selecting && graph_mouse(msg, px, py)) return; /* the commit table: hover, clicks */
	Pane *p = selecting ? selp : paneat(px, py);
	if (!p) return;
	Term *t = p->t;
	/* a click moves the keyboard to a terminal; the graph and the memo only take selections */
	if ((msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) && (p == mainp || p == rtermp || p == edp)) setfocus(p);
	int x = clampi((px - p->x - pad) / pface(p)->cw, 0, t->cols - 1), y = clampi((py - p->y - pad) / pface(p)->ch, 0, t->rows - 1);
	if (px < p->x + pad) x = 0;
	if (py < p->y + pad) y = 0;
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
		if (selecting) { if (nclicks == 1) { term_sel_extend(t, x, y); schedule(); } return; }
		b = wp & MK_LBUTTON ? 0 : wp & MK_MBUTTON ? 1 : wp & MK_RBUTTON ? 2 : 3;
		term_mouse(t, ME_MOTION, b, x, y, mods);
		return;
	}
	if (press) SetCapture(hwnd); else ReleaseCapture();
	if (b == 0 && press && mods == TM_CTRL) { open_url(t, x, y); return; }
	if (term_mouse(t, press ? ME_PRESS : ME_RELEASE, b, x, y, mods)) return;

	if (b == 0 && press) {
		DWORD now = GetMessageTime();
		nclicks = (now - lastclick < GetDoubleClickTime()) ? nclicks % 3 + 1 : 1;
		lastclick = now;
		selp = p;
		if (nclicks == 1) term_sel_start(t, x, y);
		else if (nclicks == 2) term_sel_word(t, x, y);
		else term_sel_line(t, y);
		selecting = 1;
	} else if (b == 0 && !press && selecting) {
		selecting = 0;
		if (nclicks == 1 && t->sx == t->ex && t->sy == t->ey) term_sel_clear(t);
		else copy_sel(t); /* copy on select */
	} else if (b == 2 && press && t->sel) { /* right click on a selection copies it, like conhost */
		copy_sel(t);
		term_sel_clear(t);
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
	usepane(focusp); /* gx / gy measure from the focused pane */
	cf.dwStyle = CFS_POINT;
	cf.ptCurrentPos.x = gx(T->cx);
	cf.ptCurrentPos.y = gy(T->cy);
	ImmSetCompositionWindow(imc, &cf);
	LOGFONTW lf;
	if (GetObjectW(jpfont[0], sizeof lf, &lf)) ImmSetCompositionFontW(imc, &lf);
	ImmReleaseContext(hwnd, imc);
}

/* ---------- the editor over the main column ("nterm --open FILE [+LINE]") ---------- */

static int isfile(const WCHAR *p);

/* the editor command: NTERM_EDITOR, else editor= in nterm.ini, else vim.exe on PATH, else Git's */
static void pick_editor(WCHAR *out, int n)
{
	WCHAR env[MAX_PATH], tmp[MAX_PATH];
	if (GetEnvironmentVariableW(L"NTERM_EDITOR", out, n) && out[0]) return;
	if (cfg.editor[0]) { _snwprintf(out, n, L"%ls", cfg.editor); out[n - 1] = 0; return; }
	if (SearchPathW(NULL, L"vim.exe", NULL, MAX_PATH, tmp, NULL)) {
		_snwprintf(out, n, L"\"%ls\"", tmp); out[n - 1] = 0; return;
	}
	static const WCHAR *const roots[] = { L"ProgramFiles", L"ProgramW6432", L"LOCALAPPDATA" };
	for (int i = 0; i < 3; i++) {
		if (!GetEnvironmentVariableW(roots[i], env, MAX_PATH)) continue;
		_snwprintf(tmp, MAX_PATH, i == 2 ? L"%ls\\Programs\\Git\\usr\\bin\\vim.exe" : L"%ls\\Git\\usr\\bin\\vim.exe", env);
		tmp[MAX_PATH - 1] = 0;
		if (isfile(tmp)) { _snwprintf(out, n, L"\"%ls\"", tmp); out[n - 1] = 0; return; }
	}
	_snwprintf(out, n, L"\"C:\\Program Files\\Git\\usr\\bin\\vim.exe\"");
	out[n - 1] = 0;
}

/* put the editor over the main column. When it is already open, only the keyboard moves to it */
static void openedit(const WCHAR *cwd, const WCHAR *path, int line)
{
	if (!mainp) return;
	if (edp) { setfocus(edp); return; }
	WCHAR ed[2048], cmd[4096];
	pick_editor(ed, 2048);
	if (line > 0) _snwprintf(cmd, 4096, L"%ls +%d \"%ls\"", ed, line, path);
	else _snwprintf(cmd, 4096, L"%ls \"%ls\"", ed, path);
	cmd[4095] = 0;
	edp = newpane();
	if (!edp) return;
	fitpane(edp, mx, 0, mw, wh);
	DWORD a = cwd[0] ? GetFileAttributesW(cwd) : INVALID_FILE_ATTRIBUTES;
	/* msys vim reads the encoding from the locale; without LANG it shows UTF-8 text as bytes. Set it just for this start */
	int setlang = !GetEnvironmentVariableW(L"LANG", NULL, 0) && !GetEnvironmentVariableW(L"LC_ALL", NULL, 0) &&
	              !GetEnvironmentVariableW(L"LC_CTYPE", NULL, 0);
	if (setlang) SetEnvironmentVariableW(L"LANG", L"C.UTF-8");
	int ok = spawn(edp, cmd, a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? cwd : NULL);
	if (setlang) SetEnvironmentVariableW(L"LANG", NULL);
	if (!ok) {
		freepane(edp);
		edp = NULL;
		say(mainp, "\r\n\033[90m[エディタを起動できませんでした。nterm.ini の editor= か NTERM_EDITOR を確かめてください]\033[0m\r\n");
		return;
	}
	setfocus(edp);
	drawsides();
	render();
}

/* the editor's process has ended: drop it, give the keyboard back to the main terminal and redraw it all */
static void closeedit(void)
{
	Pane *e = edp;
	if (!e) return;
	dumpscreen(e->t, L"NTERM_DUMP_OPEN");
	edp = NULL;
	if (selp == e) { selp = NULL; selecting = 0; }
	if (focusp != e) term_focus(focusp->t, 0);
	focusp = mainp; usepane(mainp);
	term_focus(mainp->t, 1);
	resetblink();
	freepane(e);
	drawsides(); /* paints the main column's frame and marks every row to draw again */
	render();
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	if (!hwnd) hwnd = h;
	switch (msg) {
	case WM_PTY: {
		Pane *tb = findpane((int)wp);
		if (tb) { drain(tb); schedule(); }
		return 0;
	}
	case WM_TIMER:
		if (wp == TIMER_DRAW) { KillTimer(h, TIMER_DRAW); timer_on = 0; render(); }
		else if (wp == TIMER_SIDE && mainp) {
			load_side();
			drawsides();
			render();
		} else if (wp == TIMER_GRAPH && mainp) {
			static int gticks;
			if (++gticks % 5 == 0 && rvis && rtab == 2) graph_sig = 1; /* every ~10 s while the tab is open: the work tree's edits are not under .git */
			graph_refresh();
		} else if (wp == TIMER_MEMO && mainp) {
			static int ticks;
			if (++ticks % 4 == 0) memo_pick(); /* about every 3 s: has another session become the newest? */
			if (ticks % 3 == 0) follow_claude(); /* about every 2 s: has Claude Code moved? */
			memo_poll();
			ag_tick();
		} else if (wp == TIMER_BLINK && mainp) {
			blink_on = !blink_on;
			T->dirty[T->cy] = 1;
			render();
		}
		return 0;
	case WM_CHILDEXIT: {
		Pane *tb = findpane((int)wp);
		if (!tb || !tb->pty) return 0;
		/* closing the pseudo console flushes its last output; let the reader drain it */
		if (tb->pc) { pClosePC(tb->pc); tb->pc = NULL; }
		WaitForSingleObject(tb->rth, 3000);
		drain(tb);
		if (tb == mainp) { dumpscreen(tb->t, L"NTERM_DUMP"); closeall(); return 0; }
		if (tb == edp) { closeedit(); return 0; }
		stoppane(tb); /* the right terminal: keep the pane, offer a restart */
		tb->dead = 1;
		say(tb, "\r\n\033[90m[終了しました。Enter で開き直します]\033[0m\r\n");
		return 0;
	}
	case WM_COPYDATA: { /* "nterm --open": cwd, path, line as three NUL terminated strings */
		const COPYDATASTRUCT *cd = (const COPYDATASTRUCT *)lp;
		if (!mainp || !cd || cd->dwData != OPEN_MAGIC || !cd->lpData || cd->cbData < 3 * sizeof(WCHAR) || cd->cbData > 65536)
			return FALSE;
		size_t n = cd->cbData / sizeof(WCHAR);
		WCHAR *b = calloc(n + 1, sizeof(WCHAR));
		if (!b) return FALSE;
		memcpy(b, cd->lpData, n * sizeof(WCHAR));
		const WCHAR *cwd = b, *path = cwd + wcslen(cwd) + 1;
		const WCHAR *ln = path < b + n ? path + wcslen(path) + 1 : b + n;
		if (ln > b + n) ln = b + n;
		if (path < b + n && *path) openedit(cwd, path, _wtoi(ln));
		free(b);
		return TRUE;
	}
	case WM_GRAPH:
		if (lp) graph_done((GitRes *)lp);
		return 0;
	case WM_DIFF:
		if (lp) diff_done((GitRes *)lp);
		return 0;
	case WM_DETAIL:
		if (lp) detail_done((GitRes *)lp);
		return 0;
	case WM_GITCHG: /* something under .git changed: compare signatures now rather than at the next 2 s tick */
		if (mainp) graph_refresh();
		return 0;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(h, &ps);
		if (memdc) present(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right, ps.rcPaint.bottom);
		EndPaint(h, &ps);
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_SIZE:
		if (wp != SIZE_MINIMIZED) resize(LOWORD(lp), HIWORD(lp));
		return 0;
	case WM_DPICHANGED: {
		RECT *r = (RECT *)lp;
		dpi = HIWORD(wp);
		loadfonts();
		ww = wh = -1; /* force a relayout from the WM_SIZE that follows */
		SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
		             SWP_NOZORDER | SWP_NOACTIVATE);
		RECT cr;
		GetClientRect(h, &cr);
		resize(cr.right, cr.bottom);
		return 0;
	}
	case WM_SETFOCUS: focused = 1; resetblink(); if (mainp) { term_focus(T, 1); schedule(); } return 0;
	case WM_KILLFOCUS: focused = 0; if (mainp) { term_focus(T, 0); schedule(); } return 0;
	case WM_CHAR: charin((WCHAR)wp, 0); return 0;
	case WM_SYSCHAR: charin((WCHAR)wp, 1); return 0;
	case WM_IME_STARTCOMPOSITION:
		if (mainp) ime_position();
		break;
	case WM_MOUSEWHEEL: {
		if (!mainp) return 0;
		POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
		ScreenToClient(h, &p);
		int up = GET_WHEEL_DELTA_WPARAM(wp) > 0, ks = GET_KEYSTATE_WPARAM(wp);
		if ((ks & MK_CONTROL) && (ks & MK_SHIFT)) {
			if (cfg.glass) { /* glass: only the background gets thinner, text stays solid */
				int a = cfg.glass_alpha + (up ? 5 : -5);
				cfg.glass_alpha = a < 0 ? 0 : a > 100 ? 100 : a;
				InvalidateRect(hwnd, NULL, FALSE);
			} else {
				setopacity(opacity + (up ? 5 : -5));
			}
			return 0;
		}
		if (ks & MK_CONTROL) { setfontsize(fontsize + (up ? 1 : -1)); return 0; }
		if (graph_active() && PtInRect(&grect, p)) { graph_scroll((up ? -3 : 3) * growh()); return 0; }
		Pane *pp = paneat(p.x, p.y);
		if (!pp) return 0;
		Term *t = pp->t;
		int x = clampi((p.x - pp->x - pad) / pface(pp)->cw, 0, t->cols - 1), y = clampi((p.y - pp->y - pad) / pface(pp)->ch, 0, t->rows - 1);
		if (term_mouse(t, ME_PRESS, up ? 64 : 65, x, y, ks & MK_SHIFT ? TM_SHIFT : 0)) return 0;
		if (t->alt) { for (int i = 0; i < 3; i++) term_key(t, up ? TK_UP : TK_DOWN, 0); }
		else { term_scroll_view(t, up ? 3 : -3); schedule(); }
		return 0;
	}
	case WM_SETCURSOR:
		if (LOWORD(lp) == HTCLIENT) {
			POINT p;
			GetCursorPos(&p);
			ScreenToClient(h, &p);
			LPCWSTR c = (dragging || ondivider(p.x)) ? IDC_SIZEWE
			            : (tabat(p.x, p.y) >= 0 || PtInRect(&newbtn, p) || graph_hit(p.x, p.y) >= 0) ? IDC_HAND
			            : paneat(p.x, p.y) ? IDC_IBEAM : IDC_ARROW;
			SetCursor(LoadCursorW(NULL, c));
			return TRUE;
		}
		break;
	case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP:
	case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MOUSEMOVE:
		if (mainp) mouse(msg, wp, lp);
		return 0;
	case WM_CLOSE:
		if (!mainp) { DestroyWindow(h); return 0; }
		closeall(); /* destroys the window */
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(h, msg, wp, lp);
}

/* ---------- startup ---------- */

/* client width that leaves cfg.cols columns for the main terminal */
static int winwidth(void)
{
	int main = 2 * pad + cfg.cols * face[0].cw, side = lay_l + lay_r;
	int w = side < 1000 ? MulDiv(main, 1000, 1000 - side) : main;
	RECT wa; /* keep the side columns on screen: no wider than 95% of the work area */
	if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0) && w > (wa.right - wa.left) * 95 / 100)
		w = (wa.right - wa.left) * 95 / 100;
	return w;
}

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


/* the main shell when nterm.ini has no shell=: Git Bash (ls, grep, ... work), else PowerShell, else cmd.exe */
static int isfile(const WCHAR *p)
{
	DWORD a = GetFileAttributesW(p);
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static const WCHAR *default_shell(WCHAR *buf, int n)
{
	WCHAR git[MAX_PATH], bash[MAX_PATH], env[MAX_PATH];
	int found = 0;
	/* git.exe on PATH lives in <Git>\cmd or <Git>\bin; bash.exe is in <Git>\bin */
	if (SearchPathW(NULL, L"git.exe", NULL, MAX_PATH, git, NULL)) {
		WCHAR *s = wcsrchr(git, L'\\');
		if (s) { *s = 0; s = wcsrchr(git, L'\\'); }
		if (s) { *s = 0; _snwprintf(bash, MAX_PATH, L"%ls\\bin\\bash.exe", git); bash[MAX_PATH - 1] = 0; found = isfile(bash); }
	}
	static const WCHAR *const roots[] = { L"ProgramFiles", L"ProgramW6432", L"LOCALAPPDATA" };
	for (int i = 0; !found && i < 3; i++) {
		if (!GetEnvironmentVariableW(roots[i], env, MAX_PATH)) continue;
		_snwprintf(bash, MAX_PATH, i == 2 ? L"%ls\\Programs\\Git\\bin\\bash.exe" : L"%ls\\Git\\bin\\bash.exe", env);
		bash[MAX_PATH - 1] = 0;
		found = isfile(bash);
	}
	if (found) {
		SetEnvironmentVariableW(L"CHERE_INVOKING", L"1"); /* stay in the folder nterm was started in */
		_snwprintf(buf, n, L"\"%ls\" --login -i", bash);
		buf[n - 1] = 0;
		return buf;
	}
	if (SearchPathW(NULL, L"pwsh.exe", NULL, MAX_PATH, git, NULL)) return L"pwsh.exe -NoLogo";
	if (SearchPathW(NULL, L"powershell.exe", NULL, MAX_PATH, git, NULL)) return L"powershell.exe -NoLogo";
	return GetEnvironmentVariableW(L"COMSPEC", buf, n) ? buf : L"cmd.exe";
}

/* "/c/Users/a" and "/cygdrive/c/x" (what Git Bash passes) -> "C:\Users\a"; slashes become backslashes */
static void msys_path(WCHAR *p)
{
	int o = wcsncmp(p, L"/cygdrive/", 10) ? 0 : 9;
	if (p[o] == L'/' && ((p[o + 1] >= L'a' && p[o + 1] <= L'z') || (p[o + 1] >= L'A' && p[o + 1] <= L'Z')) &&
	    (p[o + 2] == L'/' || p[o + 2] == 0)) {
		WCHAR rest[MAX_PATH];
		WCHAR drive = p[o + 1];
		wcsncpy(rest, p + o + 2, MAX_PATH - 1);
		rest[MAX_PATH - 1] = 0;
		_snwprintf(p, MAX_PATH, L"%lc:%ls", drive, rest[0] ? rest : L"\\");
		p[MAX_PATH - 1] = 0;
	}
	for (WCHAR *c = p; *c; c++)
		if (*c == L'/') *c = L'\\';
}

static void errout(const char *msg)
{
	HANDLE e = GetStdHandle(STD_ERROR_HANDLE);
	DWORD w;
	if (e && e != INVALID_HANDLE_VALUE) WriteFile(e, msg, (DWORD)strlen(msg), &w, NULL);
}

/* nterm --open FILE [+LINE]: ask the nterm window this shell runs in (NTERM_HWND) to open the file.
 * It only sends and exits: 0 sent, 1 not inside nterm / no such window / bad arguments */
static int send_open(int argc, WCHAR **argv)
{
	WCHAR hs[32], file[MAX_PATH] = L"", full[MAX_PATH], cwd[MAX_PATH], msg[MAX_PATH * 2 + 16], *p = msg;
	int line = 0;
	DWORD n = GetEnvironmentVariableW(L"NTERM_HWND", hs, 32);
	if (!n || n >= 32) { errout("nterm --open: NTERM_HWND is not set (run it from a shell inside nterm)\n"); return 1; }
	HWND h = (HWND)(UINT_PTR)_wcstoui64(hs, NULL, 10);
	if (!IsWindow(h)) { errout("nterm --open: the nterm window is gone\n"); return 1; }
	for (int i = 2; i < argc; i++) {
		if (argv[i][0] == L'+' && argv[i][1] >= L'0' && argv[i][1] <= L'9') line = _wtoi(argv[i] + 1);
		else if (!file[0]) { wcsncpy(file, argv[i], MAX_PATH - 1); file[MAX_PATH - 1] = 0; }
	}
	if (!file[0]) { errout("usage: nterm --open FILE [+LINE]\n"); return 1; }
	msys_path(file);
	n = GetFullPathNameW(file, MAX_PATH, full, NULL);
	if (!n || n >= MAX_PATH) { errout("nterm --open: bad path\n"); return 1; }
	if (!GetCurrentDirectoryW(MAX_PATH, cwd)) cwd[0] = 0;
	/* cwd, path, line: three strings, each ended by a NUL */
	wcscpy(p, cwd); p += wcslen(cwd) + 1;
	wcscpy(p, full); p += wcslen(full) + 1;
	p += _snwprintf(p, 12, L"%d", line) + 1;
	COPYDATASTRUCT cd;
	cd.dwData = OPEN_MAGIC;
	cd.cbData = (DWORD)((p - msg) * sizeof(WCHAR));
	cd.lpData = msg;
	DWORD_PTR res = 0;
	if (!SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 10000, &res) || !res) {
		errout("nterm --open: the nterm window did not take it\n");
		return 1;
	}
	return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
	(void)prev; (void)cmd;
	int argc;
	WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	const WCHAR *title = L"nterm";

	if (argv && argc >= 2 && !wcscmp(argv[1], L"--open")) return send_open(argc, argv);

	/* per-monitor DPI awareness (Windows 10 1703+), falling back to system DPI */
	HMODULE u32 = GetModuleHandleW(L"user32.dll");
	typedef BOOL (WINAPI *SetCtx_t)(HANDLE);
	typedef UINT (WINAPI *GetDpiWin_t)(HWND);
	SetCtx_t setctx = (SetCtx_t)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
	GetDpiWin_t getdpi = (GetDpiWin_t)(void *)GetProcAddress(u32, "GetDpiForWindow");
	if (!setctx || !setctx((HANDLE)(INT_PTR)-4)) SetProcessDPIAware();

	load_settings();
	for (int i = 1; argv && i < argc; i++) {
		if (!wcscmp(argv[i], L"-e") && i + 1 < argc) { startcmd = build_cmdline(argc, argv, i + 1); break; }
		else if (!wcscmp(argv[i], L"-f") && i + 1 < argc) { wcsncpy(cfg.font, argv[++i], LF_FACESIZE - 1); }
		else if (!wcscmp(argv[i], L"-s") && i + 1 < argc) { int s = _wtoi(argv[++i]); if (s >= 5 && s <= 72) cfg.size = s; }
		else if (!wcscmp(argv[i], L"-t") && i + 1 < argc) { title = argv[++i]; }
		else if (!wcscmp(argv[i], L"-g") && i + 1 < argc) {
			int c, r;
			if (swscanf(argv[++i], L"%dx%d", &c, &r) == 2 && c >= 10 && r >= 3) { cfg.cols = c; cfg.rows = r; }
		} else {
			fatal(L"usage: nterm [-f font] [-s size] [-g COLSxROWS] [-t title] [-e command [args...]]\n\n"
			      L"Settings are read from nterm.ini next to nterm.exe or in %APPDATA%\\nterm.");
		}
	}
	if (!startcmd) {
		WCHAR buf[MAX_PATH * 2];
		const WCHAR *sh = cfg.shell;
		if (!*sh) sh = default_shell(buf, MAX_PATH * 2);
		startcmd = _wcsdup(sh);
	}
	SetEnvironmentVariableW(L"TERM", L"xterm-256color");
	SetEnvironmentVariableW(L"COLORTERM", L"truecolor");
	SetEnvironmentVariableW(L"TERM_PROGRAM", L"nterm");

	HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
	pCreatePC = (CreatePC_t)(void *)GetProcAddress(k32, "CreatePseudoConsole");
	pResizePC = (ResizePC_t)(void *)GetProcAddress(k32, "ResizePseudoConsole");
	pClosePC = (ClosePC_t)(void *)GetProcAddress(k32, "ClosePseudoConsole");
	if (!pCreatePC || !pResizePC || !pClosePC) fatal(L"ConPTY is not available (Windows 10 1809+ required).");
	HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
	if (dwm) {
		pDwmSet = (DwmSetAttr_t)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
		pDwmExtend = (DwmExtend_t)(void *)GetProcAddress(dwm, "DwmExtendFrameIntoClientArea");
	}
	load_picture();

	HDC sdc = GetDC(NULL);
	dpi = GetDeviceCaps(sdc, LOGPIXELSY);
	ReleaseDC(NULL, sdc);
	fontsize = cfg.size;
	lay_l = cfg.left; lay_r = cfg.right;
	loadfonts();

	WNDCLASSW wc;
	ZeroMemory(&wc, sizeof wc);
	wc.lpfnWndProc = wndproc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_IBEAM);
	wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
	wc.lpszClassName = L"nterm";
	RegisterClassW(&wc);

	RECT r = { 0, 0, winwidth(), 2 * pad + cfg.rows * face[0].ch };
	AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
	hwnd = CreateWindowW(L"nterm", title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
	                     r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
	if (!hwnd) fatal(L"cannot create window");
	if (getdpi && (int)getdpi(hwnd) != dpi) { /* opened on a monitor with another scale */
		dpi = getdpi(hwnd);
		loadfonts();
		RECT r2 = { 0, 0, winwidth(), 2 * pad + cfg.rows * face[0].ch };
		AdjustWindowRect(&r2, WS_OVERLAPPEDWINDOW, FALSE);
		SetWindowPos(hwnd, NULL, 0, 0, r2.right - r2.left, r2.bottom - r2.top, SWP_NOMOVE | SWP_NOZORDER);
	}
	/* the shells nterm starts: where to send "nterm --open", and nterm.exe's folder first on PATH */
	{
		WCHAR hs[32], exe[MAX_PATH];
		_snwprintf(hs, 32, L"%llu", (unsigned long long)(UINT_PTR)hwnd);
		hs[31] = 0;
		SetEnvironmentVariableW(L"NTERM_HWND", hs);
		DWORD en = GetModuleFileNameW(NULL, exe, MAX_PATH);
		WCHAR *sl = en && en < MAX_PATH ? wcsrchr(exe, L'\\') : NULL;
		if (sl) {
			*sl = 0;
			DWORD pn = GetEnvironmentVariableW(L"PATH", NULL, 0);
			WCHAR *np = malloc((wcslen(exe) + pn + 2) * sizeof(WCHAR));
			if (np) {
				wcscpy(np, exe);
				if (pn > 1) { wcscat(np, L";"); GetEnvironmentVariableW(L"PATH", np + wcslen(np), pn); }
				SetEnvironmentVariableW(L"PATH", np);
				free(np);
			}
		}
	}
	setup_glass();
	style_titlebar();
	if (cfg.opacity < 100) setopacity(cfg.opacity);

	GetCurrentDirectoryW(MAX_PATH, side.dir);
	load_side();
	SetTimer(hwnd, TIMER_SIDE, 30000, NULL);
	SetTimer(hwnd, TIMER_GRAPH, 2000, NULL);
	SetTimer(hwnd, TIMER_MEMO, 700, NULL);
	if (!openpanes()) { /* the window exists now, so pty messages have somewhere to go */
		WCHAR msg[MAX_PATH + 64];
		_snwprintf(msg, MAX_PATH + 64, L"cannot start: %ls", startcmd);
		msg[MAX_PATH + 63] = 0;
		fatal(msg);
	}
	ShowWindow(hwnd, show);
	UpdateWindow(hwnd);
	resetblink();

	MSG m;
	while (GetMessageW(&m, NULL, 0, 0) > 0) {
		if ((m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN) && keydown(m.wParam))
			continue;
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	return 0;
}
