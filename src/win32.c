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
	int size, pad, opacity, blink, cols, rows, scrollback, linespace;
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
	cfg.pad = INI_INT(L"padding", 8);
	cfg.opacity = INI_INT(L"opacity", 100);
	cfg.blink = INI_INT(L"cursor_blink", 1);
	cfg.cols = INI_INT(L"cols", 100);
	cfg.rows = INI_INT(L"rows", 30);
	cfg.scrollback = INI_INT(L"scrollback", 10000);
	cfg.linespace = INI_INT(L"line_spacing", 2);
	if (cfg.size < 5 || cfg.size > 72) cfg.size = 12;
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
static Pane *mainp, *rtermp, *graphp, *thinkp, *toolp; /* thinkp / toolp: the AI memo tab */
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
static HFONT font[2], jpfont[2], uifont, uibold;
static int cw, ch, ascent, ww, wh, pad, dpi = 96, fontsize;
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
	Pane *ps[NPANES] = { mainp, rtermp, graphp, thinkp, toolp, edp };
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

static void loadfonts(void)
{
	int px = MulDiv(fontsize, dpi, 72);
	for (int i = 0; i < 2; i++) {
		if (font[i]) DeleteObject(font[i]);
		if (jpfont[i]) DeleteObject(jpfont[i]);
		font[i] = mkfont(cfg.font, px, i);
		jpfont[i] = mkfont(cfg.jpfont, px, i);
		if (!font[i] || !jpfont[i]) fatal(L"cannot create font");
	}
	if (uifont) DeleteObject(uifont);
	if (uibold) DeleteObject(uibold);
	uibold = CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
	                     OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
	uifont = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
	                     OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
	memset(cov, 0, sizeof cov);

	HDC tmp = CreateCompatibleDC(NULL);
	HGDIOBJ old = SelectObject(tmp, font[0]);
	TEXTMETRICW tm;
	SIZE s;
	GetTextMetricsW(tmp, &tm);
	GetTextExtentPoint32W(tmp, L"0", 1, &s);
	SelectObject(tmp, old);
	DeleteDC(tmp);
	int ls = MulDiv(cfg.linespace, dpi, 96);
	cw = s.cx > 0 ? s.cx : tm.tmAveCharWidth;
	ch = tm.tmHeight + ls;
	ascent = tm.tmAscent + ls / 2;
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

static int visible(const Pane *p)
{
	if (!p) return 0;
	if (p == mainp) return !edp; /* the editor covers the main column */
	if (p == edp) return 1;
	return rvis && ((p == rtermp && rtab == 0) || ((p == thinkp || p == toolp) && rtab == 1) ||
	               (p == graphp && rtab == 2));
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
	fillrect(x0, 0, w, tbh, cfg.bar);
	SetTextAlign(memdc, TA_LEFT | TA_TOP);
	for (int i = 0; i < 3; i++) {
		int x = x0 + w * i / 3, tw = x0 + w * (i + 1) / 3 - x;
		if (i == rtab) {
			fillrect(x, 0, tw, tbh, cfg.bg);
			fillrect(x, 0, tw, acc, cfg.cursor); /* accent line */
		}
		sidetext(rtabname[i], x, 0, tw, tbh, uifont, i == rtab ? cfg.fg : cfg.c[8], DT_CENTER);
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
	int gb = p->y + pad + p->t->rows * ch;
	fillbg(p->x, p->y, p->w, pad);
	if (gb < p->y + p->h) fillbg(p->x, gb, p->w, p->y + p->h - gb);
	term_dirty_all(p->t);
	p->lastcy = -1;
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
	else drawframe(rtab == 0 ? rtermp : graphp);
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
	DP = p;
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
	Pane *ps[NPANES] = { mainp, rtermp, graphp, thinkp, toolp, edp };
	for (int i = 0; i < NPANES; i++)
		if (visible(ps[i])) renderpane(ps[i]);
	DP = focusp;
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
	int minside = 0, minmain = 2 * pad + 20 * cw;
	int l = MulDiv(ww, lay_l, 1000), r = MulDiv(ww, lay_r, 1000);
	if (l < minside) l = minside;
	if (r < minside) r = minside;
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

static void graph_fill(int cols, int rows);

/* place a pane and size its grid to the area */
static void fitpane(Pane *p, int x, int y, int w, int h)
{
	p->x = x; p->y = y; p->w = w; p->h = h;
	int cols = (w - 2 * pad) / cw, rows = (h - 2 * pad) / ch;
	if (cols < 2) cols = 2;
	if (rows < 1) rows = 1;
	if (cols != p->t->cols || rows != p->t->rows) {
		if (p == graphp) {
			graph_fill(cols, rows); /* git log lines are cut, not wrapped: lay them out again */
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
	rvis = rw >= 2 * pad + 8 * cw && wh >= tbh + 2 * pad + 2 * ch;
	fitpane(mainp, mx, 0, mw, wh);
	if (edp) fitpane(edp, mx, 0, mw, wh);
	if (rvis) {
		fitpane(rtermp, x0, tbh, rw, wh - tbh);
		fitpane(graphp, x0, tbh, rw, wh - tbh);
		int hh = MulDiv(22, dpi, 96), mh = wh - tbh - 2 * hh, th = mh * 6 / 10;
		fitpane(thinkp, x0, tbh + hh, rw, th);
		fitpane(toolp, x0, tbh + 2 * hh + th, rw, mh - th);
	} else if (focusp != mainp && focusp != edp) {
		focusp = mainp;
	}
	drawsides();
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
static void dumpscreen(Term *t, const WCHAR *var)
{
	WCHAR path[MAX_PATH];
	if (!GetEnvironmentVariableW(var, path, MAX_PATH)) return;
	FILE *f = _wfopen(path, L"wb");
	if (!f) return;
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
static void memo_pick(void);

static int openpanes(void)
{
	mainp = newpane();
	rtermp = newpane();
	graphp = newpane();
	thinkp = newpane();
	toolp = newpane();
	if (!mainp || !rtermp || !graphp || !thinkp || !toolp) return 0;
	focusp = DP = mainp;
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
	graph_refresh();
	memo_pick();
	return 1;
}

static void closeall(void)
{
	freepane(edp); edp = NULL;
	freepane(rtermp); rtermp = NULL;
	freepane(graphp); graphp = NULL;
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
}

/* ---------- the commit graph: git log, fed into a terminal without a process ---------- */

static char *graphtext;
static size_t graphlen;
static int graph_busy;
static unsigned long long graph_sig = 1; /* never a real signature, so the first check runs git */

static DWORD WINAPI graph_thread(LPVOID arg)
{
	WCHAR *dir = arg;
	SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
	HANDLE r, w;
	char *buf = NULL;
	size_t len = 0, cap = 0;
	if (CreatePipe(&r, &w, &sa, 0)) {
		SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
		STARTUPINFOW si;
		PROCESS_INFORMATION pi;
		ZeroMemory(&si, sizeof si);
		si.cb = sizeof si;
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdOutput = si.hStdError = w;
		WCHAR cmd[] = L"git --no-pager log --graph --oneline --decorate --color=always -n 400";
		BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, dir[0] ? dir : NULL, &si, &pi);
		CloseHandle(w);
		if (ok) {
			char b[8192];
			DWORD n;
			while (ReadFile(r, b, sizeof b, &n, NULL) && n) {
				if (len + n > 4u << 20) continue; /* keep reading so git can finish, but stop storing */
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
		} else {
			static const char miss[] = "git が見つかりません（PATH を確かめてください）";
			if ((buf = malloc(sizeof miss)) != NULL) { memcpy(buf, miss, sizeof miss); len = sizeof miss - 1; }
		}
		CloseHandle(r);
	}
	free(dir);
	if (!PostMessageW(hwnd, WM_GRAPH, (WPARAM)len, (LPARAM)buf)) free(buf);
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

/* rebuild the graph terminal from the last git output, newest commits at the top */
static void graph_fill(int cols, int rows)
{
	Term *t = term_new(cols, rows, 4000, ttywrite, graphp);
	if (!t) return;
	term_set_colors(t, cfg.c, cfg.fg, cfg.bg, cfg.cursor);
	term_set_selection_color(t, cfg.sel);
	term_write(t, "\033[?7l\033[?25l", 11); /* cut long lines; no cursor */
	if (graphtext && graphlen) {
		const char *s = graphtext, *e = s + graphlen;
		while (s < e) {
			const char *nl = memchr(s, '\n', (size_t)(e - s));
			size_t k = nl ? (size_t)(nl - s) : (size_t)(e - s);
			if (k && s[k - 1] == '\r') k--;
			cutline(t, s, k, cols);
			if (!nl || nl + 1 >= e) break;
			term_write(t, "\r\n", 2);
			s = nl + 1;
		}
	} else {
		const char *m = graph_busy ? "\033[90m読み込み中…\033[0m" : "\033[90m(git log の出力がありません)\033[0m";
		term_write(t, m, strlen(m));
	}
	term_scroll_view(t, t->sb_len);
	if (selp == graphp) { selp = NULL; selecting = 0; }
	term_free(graphp->t);
	graphp->t = t;
	term_dirty_all(t);
	graphp->lastcy = -1;
}

static unsigned long long ftime_of(const WCHAR *dir, const WCHAR *name)
{
	WCHAR p[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA a;
	if (!dir[0]) return 0;
	_snwprintf(p, MAX_PATH, L"%ls\\%ls", dir, name);
	p[MAX_PATH - 1] = 0;
	if (!GetFileAttributesExW(p, GetFileExInfoStandard, &a)) return 0;
	return ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}

/* changes when a commit, checkout, branch or fetch touches the repository */
static unsigned long long graph_signature(void)
{
	return ftime_of(side.gitdir, L"HEAD") + ftime_of(side.gitdir, L"logs\\HEAD") * 3 +
	       ftime_of(side.common, L"packed-refs") * 5 + ftime_of(side.common, L"refs\\heads") * 7 +
	       ftime_of(side.common, L"refs\\remotes") * 11 + ftime_of(side.common, L"refs\\tags") * 13;
}

static void graph_refresh(void)
{
	if (graph_busy || !graphp) return;
	unsigned long long sig = graph_signature();
	if (sig == graph_sig) return;
	graph_sig = sig;
	WCHAR *dir = _wcsdup(side.dir);
	if (!dir) return;
	graph_busy = 1;
	HANDLE th = CreateThread(NULL, 0, graph_thread, dir, 0, NULL);
	if (th) CloseHandle(th);
	else { graph_busy = 0; free(dir); }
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
	memo_poll();
}

/* "C:/Users/a/" -> "c:\users\a" for comparing folders */
static void normdir(WCHAR *s)
{
	size_t n;
	for (WCHAR *c = s; *c; c++) *c = *c == L'/' ? L'\\' : towlower(*c);
	while ((n = wcslen(s)) > 3 && s[n - 1] == L'\\') s[n - 1] = 0;
}

/* is the Codex log at path a session in this folder? (the log's folder is cached: it never changes,
 * but this folder does when the shell moves) */
static int codex_here(const WCHAR *path, const WCHAR *name)
{
	static struct { WCHAR name[128], dir[MAX_PATH]; } cache[64];
	static int next;
	char cwd[MAX_PATH];
	WCHAR here_d[MAX_PATH], logd[MAX_PATH] = L"";
	int here = 0;
	wcscpy(here_d, side.dir);
	normdir(here_d);
	for (int i = 0; i < 64; i++)
		if (cache[i].name[0] && !wcscmp(cache[i].name, name)) return cache[i].dir[0] && !wcscmp(cache[i].dir, here_d);
	/* the session_meta line is the first one: read the head of the file */
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f != INVALID_HANDLE_VALUE) {
		char *b = malloc(65537);
		DWORD got = 0;
		if (b && ReadFile(f, b, 65536, &got, NULL)) {
			b[got] = 0;
			if (side_codex_cwd(b, cwd, sizeof cwd)) {
				u2w(cwd, logd, MAX_PATH);
				normdir(logd);
				here = !wcscmp(logd, here_d);
			}
		}
		free(b);
		CloseHandle(f);
	}
	wcsncpy(cache[next].name, name, 127);
	cache[next].name[127] = 0;
	wcscpy(cache[next].dir, logd);
	next = (next + 1) % 64;
	return here;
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
	graph_sig = 1; /* never a real signature: the next check runs git in the new folder */
	graph_refresh();
	memo.who = 0;  /* forget the old folder's log, then look for this one's */
	memo.path[0] = 0;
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
	Pane *ps[NPANES] = { mainp, rtermp, graphp, thinkp, toolp, edp };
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
	Pane *p = selecting ? selp : paneat(px, py);
	if (!p) return;
	Term *t = p->t;
	/* a click moves the keyboard to a terminal; the graph and the memo only take selections */
	if ((msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) && (p == mainp || p == rtermp || p == edp)) setfocus(p);
	int x = clampi((px - p->x - pad) / cw, 0, t->cols - 1), y = clampi((py - p->y - pad) / ch, 0, t->rows - 1);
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
	DP = focusp; /* gx / gy measure from the focused pane */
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
	focusp = DP = mainp;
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
			graph_refresh();
		} else if (wp == TIMER_MEMO && mainp) {
			static int ticks;
			if (++ticks % 4 == 0) memo_pick(); /* about every 3 s: has another session become the newest? */
			memo_poll();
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
		free(graphtext);
		graphtext = (char *)lp;
		graphlen = graphtext ? (size_t)wp : 0;
		graph_busy = 0;
		if (graphp) {
			graph_fill(graphp->t->cols, graphp->t->rows);
			schedule();
		}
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
		Pane *pp = paneat(p.x, p.y);
		if (!pp) return 0;
		Term *t = pp->t;
		int x = clampi((p.x - pp->x - pad) / cw, 0, t->cols - 1), y = clampi((p.y - pp->y - pad) / ch, 0, t->rows - 1);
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
			            : (tabat(p.x, p.y) >= 0 || PtInRect(&newbtn, p)) ? IDC_HAND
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
	int main = 2 * pad + cfg.cols * cw, side = lay_l + lay_r;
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

	RECT r = { 0, 0, winwidth(), 2 * pad + cfg.rows * ch };
	AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
	hwnd = CreateWindowW(L"nterm", title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
	                     r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
	if (!hwnd) fatal(L"cannot create window");
	if (getdpi && (int)getdpi(hwnd) != dpi) { /* opened on a monitor with another scale */
		dpi = getdpi(hwnd);
		loadfonts();
		RECT r2 = { 0, 0, winwidth(), 2 * pad + cfg.rows * ch };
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
