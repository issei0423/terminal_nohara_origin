/* config.h - edit and recompile (suckless style) */
#ifndef CONFIG_H
#define CONFIG_H

/* X11 build only. The Windows build reads nterm.ini at runtime instead (see nterm.ini). */
static const char *cfg_font = "monospace:size=12";   /* fontconfig pattern */

static const int cfg_cols = 100, cfg_rows = 30;
static const int cfg_border = 2;               /* inner padding in pixels */
static const int cfg_scrollback = 5000;        /* lines */

/* 0xRRGGBB */
static const unsigned cfg_colors[16] = {
	0x1d1f21, 0xcc6666, 0xb5bd68, 0xf0c674,
	0x81a2be, 0xb294bb, 0x8abeb7, 0xc5c8c6,
	0x666666, 0xd54e53, 0xb9ca4a, 0xe7c547,
	0x7aa6da, 0xc397d8, 0x70c0b1, 0xeaeaea,
};
static const unsigned cfg_fg = 0xd8d8d8;
static const unsigned cfg_bg = 0x161719;
static const unsigned cfg_cursor = 0xd8d8d8;

#endif
