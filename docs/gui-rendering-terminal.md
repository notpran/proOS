# Interface Rendering and Windowed Terminal

## Application and surface model

Applications run in the existing kernel process model; this phase does not add
user address spaces or a new process manager. An application creates a
`gui_window_t` with `gui_window_create`, keeps its content in the owned
`gfx_surface_t`, sets a window title with `gui_window_set_title`, and handles
input, close, and resize through the window event callback. The compositor
positions and clips the surface and renders the title bar and window controls.
Moving a window changes only its screen position; its surface remains intact.

The terminal is a standalone module in `gui/terminal.c`. It opens from the
third dock item and restores if minimized. The desktop does not open demo
windows at startup. Closing the terminal destroys its window surface and a
later launch creates a fresh terminal instance. Only the focused, visible,
non-minimized window receives keyboard events.

## Reusable interface renderer

`gui/ui.h` exposes `gui_ui_t`, a rendering context bound to any
`gfx_surface_t`. The context owns no pixels; it carries foreground/background
colors, character and line spacing, and a clip rectangle. Coordinates are
relative to the bound surface.

Available operations:

- `gui_ui_fill_rect`, `gui_ui_draw_rect`, and `gui_ui_draw_line`;
- `gui_ui_draw_text`, including newline/carriage-return handling, optional
  wrapping, per-cell foreground/background, and spacing;
- `gui_ui_draw_bitmap_1bpp` for clipped monochrome bitmap data;
- `gui_ui_draw_button` for a basic pressed/unpressed button;
- `gui_ui_set_colors`, `gui_ui_set_spacing`, and `gui_ui_set_clip`;
- `gui_ui_request_redraw` to request a compositor repaint after changing UI
  state or a window surface.

Drawing is clipped to both the context clip and the target surface, using the
existing graphics primitives and compositor. The compositor redraws on input
or invalidation and also periodically for the desktop uptime display. A redraw
still composites the complete frame; regional damage tracking and partial
framebuffer presentation are not implemented.

## Text rendering

The GUI renderer uses the repository's freestanding 8x8 ASCII bitmap font in
`kernel/fb_font.h` (characters 32 through 127, with unsupported bytes replaced
by `?`). Glyph bits use the same least-significant-bit-left convention as the
existing framebuffer graphics code. No external font or runtime dependency is
introduced. Text cells are painted in the selected background color before
foreground glyph pixels, which keeps redraws clean on application surfaces.

The existing shell's 5x5 helper remains for the compact desktop menu and dock;
application text, terminal output, and window titles use the reusable 8x8
renderer.

## Terminal state and drawing

The terminal keeps a fixed-capacity 8 KiB output buffer, a 256-byte editable
input line, and eight command-history entries. Output wraps at the current
window's text columns. A bounded line-offset table is rebuilt when drawing so
the terminal can show the latest rows or scroll to earlier output. When the
buffer fills, old output is discarded from its beginning. Enter submits a
line, Backspace edits it, and Up/Down navigate command history. Page Up/Page
Down scroll output; mouse-wheel scrolling is handled if a scroll event is
provided, but the current PS/2 mouse path does not generate wheel events.

The terminal redraws its own window surface after edits, output, or resize.
Its dimensions are derived from the resized surface, so columns, wrapped
lines, and visible rows are recalculated. Window resizing preserves the
existing surface until the terminal's resize callback redraws it. Moving,
minimizing, restoring, and compositor repaints do not clear terminal contents.
The initial window is capped at 640x420 and requires at least a 260x140
framebuffer to launch.

## Shell backend and input/output flow

Keyboard and mouse events continue through the existing input service, IPC,
desktop ingress, and compositor. The compositor dispatches key events only to
the focused window. Terminal mouse events do not edit the command line.

On Enter, `gui/terminal.c` calls `shell_execute_line` from the existing
`kernel/shell.c`. The dispatcher and its command implementations are shared
with recovery CLI; unknown commands use the shell's existing diagnostic.
`kernel/vga.c` provides a temporary text-output sink that redirects the
dispatcher’s `vga_write*`, backspace, and clear operations to terminal output
for the duration of a graphical command. The sink is removed immediately
after dispatch, so the recovery console retains its normal VGA/VBE output.
The existing command set is unchanged. Package `install` and `update`
commands are dispatched to a worker process so the Terminal remains
interactive; their output is queued for terminal rendering and the dock is
rescanned when the operation finishes. Other commands execute synchronously
in the GUI service process, so a long-running command can temporarily delay
GUI input and repaint processing.

Escape still requests CLI recovery. The existing recovery shell and input
handoff remain in place.

## QEMU verification

The project built successfully with the existing freestanding Clang
toolchain. The resulting `build/kernel.bin` is 283,104 bytes, within the
configured 327,680-byte kernel load reservation.

The image was booted in QEMU and queried through QMP. A captured framebuffer
showed the desktop and managed Terminal window. QMP keyboard/mouse events
verified:

- `help` output and command dispatcher output render in the window;
- Backspace corrected an edited command before Enter;
- `echo hello` output and unknown-command diagnostics appear in the terminal;
- `clear` clears terminal output;
- resizing and title-bar movement work, with terminal output surviving a
  resize;
- Page Up and Page Down move through prior output and return to the newest
  lines;
- minimizing the terminal and restoring it from the dock works;
- a different focused test window receives keyboard input instead of the
  terminal;
- closing the terminal and launching it again from the dock works.

This was an emulator input/screenshot smoke test, not a complete automated
test of every command or scrolling boundary. The recovery path and physical
hardware were not exercised in this run.
