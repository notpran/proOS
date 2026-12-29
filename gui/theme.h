#ifndef GUI_THEME_H
#define GUI_THEME_H

#include <stdint.h>

/*
 * Shared GUI theme: one palette and one 18px baked font (11x22 cells) for
 * the shell, compositor, Terminal, Editor, and the widgets in ui.c.
 *
 * Pixels are 0x00RRGGBB (full 24-bit colour packed in a 32-bit word), so the
 * GUI already has the full colour space; these constants only name roles.
 * The palette is a soft blue-slate base with muted teal and amber accents.
 */
#define THEME_FONT_WIDTH 11
#define THEME_FONT_HEIGHT 22

/* Surfaces */
#define THEME_BLACK              0x00000000u
#define THEME_WHITE              0x00FFFFFFu
#define THEME_DEEP               0x00121A24u /* terminal background */
#define THEME_BACKGROUND         0x0016202Bu /* editor background */
#define THEME_SURFACE            0x001E2B38u /* gutters */
#define THEME_SURFACE_ALT        0x00213242u /* current line */
#define THEME_TOOLBAR            0x00233140u
#define THEME_DOCK               0x00233242u
#define THEME_BAR                0x001A2432u
#define THEME_MENU_PANEL         0x00263546u
#define THEME_PANEL              0x00253445u
#define THEME_PANEL_ALT          0x001D2A3Au
#define THEME_SELECTION          0x0032506Au
#define THEME_TITLE              0x00222E3Du

/* Borders */
#define THEME_EDGE               0x00384D62u
#define THEME_EDGE_STRONG        0x00617E96u
#define THEME_MENU_BUTTON_HOVER  0x00384D62u

/* Text */
#define THEME_TEXT               0x00EEF3F8u
#define THEME_TEXT_SOFT          0x00E1EAF1u
#define THEME_TEXT_INK           0x00D9E5EFu
#define THEME_TEXT_MUTED         0x0098AEC0u
#define THEME_TEXT_DIM           0x008FA6BAu
#define THEME_TEXT_BAR_MUTED     0x00A3B6C7u
#define THEME_ICON               0x00D5E7F2u

/* Accents */
#define THEME_ACCENT             0x005FB8AEu
#define THEME_ACCENT_GREEN       0x0079D6B4u
#define THEME_WARN               0x00F0BE6Bu
#define THEME_DANGER             0x00E88A8Au
#define THEME_WINDOW_CLOSE       0x00C94F4Fu
#define THEME_WINDOW_BORDER      0x004F9BD6u

/* Wallpaper */
#define THEME_WALLPAPER_TOP      0x0023384Du
#define THEME_WALLPAPER_BOTTOM   0x00131E2Cu
#define THEME_WALLPAPER_LINE     0x00324F68u

/* Controls */
#define THEME_BUTTON             0x004E6A84u
#define THEME_BUTTON_PRESSED     0x00344D63u
#define THEME_BUTTON_EDGE        0x00C9D8E4u
#define THEME_BUTTON_EDGE_DOWN   0x007A93A8u

/* Font: returns the 11x22 4-bit coverage glyph for one printable ASCII
 * character (32..127), with '?' for anything else. Defined once in gui/ui.c. */
const uint8_t *gui_theme_glyph(unsigned char value);

#endif
