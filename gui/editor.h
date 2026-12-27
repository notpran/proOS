#ifndef GUI_EDITOR_H
#define GUI_EDITOR_H

/* Opens the one Editor window (or focuses it if already open).
 * Inside it: up to 4 files open as tabs, a folder tree on the left
 * (starts at /Volumes/Disk0), and any full path may be opened or saved,
 * e.g. /Volumes/Disk0/README.MD -- not only /Users/ and /Temp/. */
int gui_editor_open(void);
int gui_editor_open_path(const char *path);

#endif
