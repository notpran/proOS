/* FILES.PMD - Yazi-inspired 3-pane TUI file manager for proOS (Ring 3).
 *
 * Layout (64 columns x 22 rows, fits cleanly in the GUI terminal window):
 *   Row 0:      Breadcrumb header (path + entry count)
 *   Row 1:      Divider
 *   Rows 2..19: Parent pane | Current pane | Preview pane
 *   Row 20:     Divider
 *   Row 21:     Status message + keybind legend
 *
 * Keys:
 *   j / Down   move selection down
 *   k / Up     move selection up
 *   l / Enter / Right  enter directory or open (view) file
 *   j / k in file view scroll the opened file's text
 *   h / Left   go to parent directory
 *   n          new directory (inside /Users/ or /Temp/)
 *   r          refresh
 *   /          jump to /
 *   u          jump to /Users
 *   v          jump to /Volumes/Disk0
 *   t          jump to /Temp
 *   d          jump to /Devices
 *   q / Esc    quit (or exit file view)
 */
#include "sdk/proos.h"

#define FM_PATH_CAP 128u
#define FM_LIST_CAP 2048u
#define FM_PREVIEW_CAP 2048u
#define FM_MAX_ENTRIES 48u
#define FM_NAME_CAP 32u
#define FM_VIEW_ROWS 16u

#define COL_PARENT 14u
#define COL_CUR 21u
#define COL_PREV 25u

struct fm_entry
{
    char name[FM_NAME_CAP];
    int is_dir;
};

static char cur_path[FM_PATH_CAP];
static char parent_path[FM_PATH_CAP];
static char tmp_path[FM_PATH_CAP];
static char input_buf[64];
static char list_buf[FM_LIST_CAP];
static char preview_buf[FM_PREVIEW_CAP];
static char frame_buf[4096];

static struct fm_entry parent_entries[FM_MAX_ENTRIES];
static uint32_t parent_count;
static struct fm_entry cur_entries[FM_MAX_ENTRIES];
static uint32_t cur_count;
static uint32_t cur_sel;
static uint32_t cur_scroll;
static int viewing_file;
static uint32_t view_scroll; /* first preview line shown in file view */
static int input_mkdir;
static uint32_t input_len;
static const char *status_msg = "Ready";

static uint32_t str_len(const char *s)
{
    uint32_t n = 0;
    while (s[n])
        ++n;
    return n;
}

static void str_copy(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0;
    if (!cap)
        return;
    while (src[i] && i + 1u < cap)
    {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

static int str_eq(const char *a, const char *b)
{
    uint32_t i = 0;
    while (a[i] && b[i] && a[i] == b[i])
        ++i;
    return a[i] == '\0' && b[i] == '\0';
}

static void frame_push_char(uint32_t *pos, char ch)
{
    if (*pos + 1u < sizeof(frame_buf))
        frame_buf[(*pos)++] = ch;
}

static void frame_push_str(uint32_t *pos, const char *s)
{
    while (*s)
        frame_push_char(pos, *s++);
}

static void frame_push_pad(uint32_t *pos, const char *s, uint32_t width)
{
    uint32_t n = 0;
    while (s[n] && n < width)
    {
        frame_push_char(pos, s[n]);
        ++n;
    }
    while (n < width)
    {
        frame_push_char(pos, ' ');
        ++n;
    }
}

static void frame_push_u32(uint32_t *pos, uint32_t v)
{
    char tmp[12];
    uint32_t n = 0;
    if (v == 0)
        tmp[n++] = '0';
    while (v > 0 && n < sizeof(tmp))
    {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0)
        frame_push_char(pos, tmp[--n]);
}

static void compute_parent(const char *path, char *out, uint32_t cap)
{
    uint32_t len = str_len(path);
    if (len <= 1u)
    {
        str_copy(out, cap, "/");
        return;
    }
    while (len > 1u && path[len - 1u] == '/')
        --len;
    while (len > 1u && path[len - 1u] != '/')
        --len;
    if (len > 1u)
        --len;
    if (len == 0)
        len = 1u;
    uint32_t i = 0;
    while (i < len && i + 1u < cap)
    {
        out[i] = path[i];
        ++i;
    }
    out[i] = '\0';
}

static void join_path(const char *base, const char *name, char *out, uint32_t cap)
{
    uint32_t pos = 0;
    uint32_t blen = str_len(base);
    for (uint32_t i = 0; i < blen && pos + 1u < cap; ++i)
        out[pos++] = base[i];
    if (pos > 0 && out[pos - 1u] != '/' && pos + 1u < cap)
        out[pos++] = '/';
    for (uint32_t i = 0; name[i] && pos + 1u < cap; ++i)
        out[pos++] = name[i];
    out[pos] = '\0';
}

static uint32_t parse_listing(const char *raw, struct fm_entry *out, uint32_t max_entries)
{
    uint32_t count = 0;
    uint32_t i = 0;
    while (raw[i] && count < max_entries)
    {
        while (raw[i] == '\n' || raw[i] == '\r' || raw[i] == ' ' || raw[i] == '\t')
            ++i;
        if (!raw[i])
            break;
        uint32_t n = 0;
        char name[FM_NAME_CAP];
        while (raw[i] && raw[i] != '\n' && raw[i] != '\r')
        {
            if (n + 1u < FM_NAME_CAP)
                name[n++] = raw[i];
            ++i;
        }
        while (n > 0 && (name[n - 1u] == ' ' || name[n - 1u] == '\t'))
            --n;
        name[n] = '\0';
        if (n == 0 || str_eq(name, ".") || str_eq(name, ".."))
            continue;

        int is_dir = 0;
        if (n > 0 && name[n - 1u] == '/')
        {
            is_dir = 1;
            name[--n] = '\0';
        }
        else if (n > 6u && name[0] == '[' && name[1] == 'D' && name[2] == 'I' &&
                 name[3] == 'R' && name[4] == ']' && name[5] == ' ')
        {
            is_dir = 1;
            for (uint32_t j = 6u; j <= n; ++j)
                name[j - 6u] = name[j];
        }
        str_copy(out[count].name, FM_NAME_CAP, name);
        out[count].is_dir = is_dir;
        ++count;
    }
    return count;
}

static void refresh_preview(void)
{
    preview_buf[0] = '\0';
    if (cur_count == 0)
    {
        str_copy(preview_buf, sizeof(preview_buf), "(empty directory)");
        return;
    }
    if (cur_sel >= cur_count)
        cur_sel = cur_count - 1u;
    join_path(cur_path, cur_entries[cur_sel].name, tmp_path, sizeof(tmp_path));

    /* Listing the selected path succeeds only for folders -- including
     * empty ones (rc == 0), which used to fall through to the file read
     * below and wrongly show "(unreadable)". */
    int32_t rc = pmd_file_list(tmp_path, preview_buf, sizeof(preview_buf));
    if (rc >= 0)
    {
        cur_entries[cur_sel].is_dir = 1;
        if (rc == 0)
            str_copy(preview_buf, sizeof(preview_buf), "(empty folder)");
        else
            preview_buf[rc] = '\0';
        return;
    }
    rc = pmd_file_read(tmp_path, preview_buf, sizeof(preview_buf) - 1u);
    if (rc >= 0)
    {
        preview_buf[rc] = '\0';
        if (rc == 0)
            str_copy(preview_buf, sizeof(preview_buf), "(empty file)");
        return;
    }
    /* -2 from the read syscall: file is bigger than the preview buffer. */
    if (rc == -2)
        str_copy(preview_buf, sizeof(preview_buf),
                 "(too big to preview - open it in Editor)");
    else
        str_copy(preview_buf, sizeof(preview_buf), "(cannot read this file)");
}

/* Returns 0 if the current folder listed OK, -1 if not. Callers use the
 * return value instead of comparing status strings. */
static int reload_dir(void)
{
    compute_parent(cur_path, parent_path, sizeof(parent_path));
    parent_count = 0;
    cur_count = 0;

    list_buf[0] = '\0';
    if (pmd_file_list(parent_path, list_buf, sizeof(list_buf)) >= 0)
        parent_count = parse_listing(list_buf, parent_entries, FM_MAX_ENTRIES);

    int list_ok = 0;
    list_buf[0] = '\0';
    if (pmd_file_list(cur_path, list_buf, sizeof(list_buf)) >= 0)
    {
        list_ok = 1;
        cur_count = parse_listing(list_buf, cur_entries, FM_MAX_ENTRIES);
        /* Probe every entry that the listing did not mark as a folder
         * (older formats without the trailing '/'): try listing it --
         * only folders list successfully. (Was capped at 16 entries,
         * so folders past that showed as files and would not open.) */
        for (uint32_t i = 0; i < cur_count; ++i)
        {
            if (cur_entries[i].is_dir)
                continue;
            join_path(cur_path, cur_entries[i].name, tmp_path, sizeof(tmp_path));
            char probe[32];
            if (pmd_file_list(tmp_path, probe, sizeof(probe)) >= 0)
                cur_entries[i].is_dir = 1;
        }
    }
    else
    {
        status_msg = "Cannot list directory";
    }

    if (cur_sel >= cur_count)
        cur_sel = cur_count ? cur_count - 1u : 0u;
    if (cur_sel < cur_scroll)
        cur_scroll = cur_sel;
    if (cur_sel >= cur_scroll + FM_VIEW_ROWS)
        cur_scroll = cur_sel - FM_VIEW_ROWS + 1u;

    refresh_preview();
    return list_ok ? 0 : -1;
}

static void copy_preview_line(const char *src, uint32_t line_idx, char *dst, uint32_t cap)
{
    uint32_t cur_line = 0;
    uint32_t i = 0;
    while (src[i] && cur_line < line_idx)
    {
        if (src[i] == '\n')
            ++cur_line;
        ++i;
    }
    uint32_t out = 0;
    while (src[i] && src[i] != '\n' && src[i] != '\r' && out + 1u < cap)
    {
        char c = src[i++];
        dst[out++] = (c >= 0x20 && c <= 0x7E) ? c : '.';
    }
    dst[out] = '\0';
}

static void render_file_view(void)
{
    uint32_t pos = 0;
    frame_push_str(&pos, "FILES VIEW: ");
    frame_push_str(&pos, tmp_path);
    frame_push_str(&pos, "\n");
    for (uint32_t i = 0; i < 62u; ++i)
        frame_push_char(&pos, '-');
    frame_push_char(&pos, '\n');

    char line[64];
    for (uint32_t row = 0; row < FM_VIEW_ROWS; ++row)
    {
        copy_preview_line(preview_buf, view_scroll + row, line, sizeof(line));
        frame_push_str(&pos, line);
        frame_push_char(&pos, '\n');
    }
    for (uint32_t i = 0; i < 62u; ++i)
        frame_push_char(&pos, '-');
    frame_push_str(&pos, "\n[j/k] scroll  [Esc/h/q] back to directory\n");
    frame_buf[pos] = '\0';
    pmd_tty_clear();
    (void)pmd_write(frame_buf, pos);
}

static void render(void)
{
    if (viewing_file)
    {
        render_file_view();
        return;
    }
    uint32_t pos = 0;
    frame_push_str(&pos, "YAZI-FM  ");
    frame_push_pad(&pos, cur_path, 42u);
    frame_push_str(&pos, " [");
    frame_push_u32(&pos, cur_count);
    frame_push_str(&pos, "]\n");
    for (uint32_t i = 0; i < COL_PARENT; ++i)
        frame_push_char(&pos, '-');
    frame_push_char(&pos, '+');
    for (uint32_t i = 0; i < COL_CUR; ++i)
        frame_push_char(&pos, '-');
    frame_push_char(&pos, '+');
    for (uint32_t i = 0; i < COL_PREV; ++i)
        frame_push_char(&pos, '-');
    frame_push_char(&pos, '\n');

    char p_text[COL_PARENT + 1u];
    char c_text[COL_CUR + 1u];
    char v_text[COL_PREV + 1u];

    for (uint32_t row = 0; row < FM_VIEW_ROWS; ++row)
    {
        if (row < parent_count)
            str_copy(p_text, sizeof(p_text), parent_entries[row].name);
        else
            p_text[0] = '\0';
        frame_push_pad(&pos, p_text, COL_PARENT);
        frame_push_char(&pos, '|');

        uint32_t idx = cur_scroll + row;
        if (idx < cur_count)
        {
            uint32_t k = 0;
            c_text[k++] = (idx == cur_sel) ? '>' : ' ';
            c_text[k++] = cur_entries[idx].is_dir ? '/' : ' ';
            for (uint32_t j = 0; cur_entries[idx].name[j] && k + 1u < sizeof(c_text); ++j)
                c_text[k++] = cur_entries[idx].name[j];
            c_text[k] = '\0';
        }
        else if (row == 0 && cur_count == 0)
        {
            str_copy(c_text, sizeof(c_text), " (empty)");
        }
        else
        {
            c_text[0] = '\0';
        }
        frame_push_pad(&pos, c_text, COL_CUR);
        frame_push_char(&pos, '|');

        copy_preview_line(preview_buf, row, v_text, sizeof(v_text));
        frame_push_pad(&pos, v_text, COL_PREV);
        frame_push_char(&pos, '\n');
    }

    for (uint32_t i = 0; i < 62u; ++i)
        frame_push_char(&pos, '-');
    frame_push_char(&pos, '\n');

    if (input_mkdir)
    {
        frame_push_str(&pos, "mkdir> ");
        frame_push_str(&pos, input_buf);
        frame_push_str(&pos, "_\n");
    }
    else
    {
        frame_push_str(&pos, status_msg);
        frame_push_str(&pos, " | j/k l/h n:dir u:usr v:dsk q:exit\n");
    }
    frame_buf[pos] = '\0';
    pmd_tty_clear();
    (void)pmd_write(frame_buf, pos);
}

static void jump_to(const char *path)
{
    str_copy(cur_path, sizeof(cur_path), path);
    cur_sel = 0;
    cur_scroll = 0;
    viewing_file = 0;
    status_msg = "Opened";
    reload_dir();
}

int main(void)
{
    struct pmd_key_event ev;
    /* Start on the boot volume: listing "/" (an empty RAMFS root) shows
     * nothing, while Disk0 is where the user's files/bundles live. */
    str_copy(cur_path, sizeof(cur_path), "/Volumes/Disk0");
    if (reload_dir() < 0)
        jump_to("/Users");
    render();

    for (;;)
    {
        if (pmd_tty_read_wait(&ev) < 0)
            pmd_exit(1);

        char ch = (char)ev.ch;
        uint32_t code = ev.code;

        if (input_mkdir)
        {
            if (code == PMD_KEY_ESCAPE)
            {
                input_mkdir = 0;
                input_len = 0;
                input_buf[0] = '\0';
                status_msg = "Canceled";
            }
            else if (ch == '\r' || ch == '\n')
            {
                input_buf[input_len] = '\0';
                if (input_len > 0)
                {
                    join_path(cur_path, input_buf, tmp_path, sizeof(tmp_path));
                    if (pmd_file_mkdir(tmp_path) == 0)
                        status_msg = "Dir created";
                    else
                        status_msg = "mkdir failed (use /Users)";
                }
                input_mkdir = 0;
                input_len = 0;
                input_buf[0] = '\0';
                reload_dir();
            }
            else if ((ch == '\b' || ch == 0x7F) && input_len > 0)
            {
                input_buf[--input_len] = '\0';
            }
            else if (ch >= 0x20 && ch <= 0x7E && input_len + 1u < sizeof(input_buf))
            {
                input_buf[input_len++] = ch;
                input_buf[input_len] = '\0';
            }
            render();
            continue;
        }

        if (viewing_file)
        {
            if (code == PMD_KEY_ESCAPE || ch == 'q' || ch == 'h' || code == PMD_KEY_ARROW_LEFT)
            {
                viewing_file = 0;
                view_scroll = 0;
                status_msg = "Ready";
                render();
            }
            else if (ch == 'j' || code == PMD_KEY_ARROW_DOWN ||
                     code == PMD_KEY_PAGE_DOWN)
            {
                /* Scroll the opened file's preview (was stuck at line 1). */
                uint32_t lines = 1;
                for (uint32_t i = 0; preview_buf[i]; ++i)
                    if (preview_buf[i] == '\n')
                        ++lines;
                uint32_t step = code == PMD_KEY_PAGE_DOWN ? FM_VIEW_ROWS : 1u;
                uint32_t max_scroll = lines > FM_VIEW_ROWS ? lines - FM_VIEW_ROWS : 0u;
                view_scroll += step;
                if (view_scroll > max_scroll)
                    view_scroll = max_scroll;
                render();
            }
            else if (ch == 'k' || code == PMD_KEY_ARROW_UP ||
                     code == PMD_KEY_PAGE_UP)
            {
                uint32_t step = code == PMD_KEY_PAGE_UP ? FM_VIEW_ROWS : 1u;
                view_scroll = step > view_scroll ? 0u : view_scroll - step;
                render();
            }
            continue;
        }

        if (ch == 'q' || code == PMD_KEY_ESCAPE)
            pmd_exit(0);
        else if (ch == 'j' || code == PMD_KEY_ARROW_DOWN)
        {
            if (cur_sel + 1u < cur_count)
            {
                ++cur_sel;
                if (cur_sel >= cur_scroll + FM_VIEW_ROWS)
                    cur_scroll = cur_sel - FM_VIEW_ROWS + 1u;
                refresh_preview();
            }
        }
        else if (ch == 'k' || code == PMD_KEY_ARROW_UP)
        {
            if (cur_sel > 0)
            {
                --cur_sel;
                if (cur_sel < cur_scroll)
                    cur_scroll = cur_sel;
                refresh_preview();
            }
        }
        else if (ch == 'h' || code == PMD_KEY_ARROW_LEFT)
        {
            compute_parent(cur_path, tmp_path, sizeof(tmp_path));
            jump_to(tmp_path);
        }
        else if (ch == 'l' || ch == '\r' || ch == '\n' || code == PMD_KEY_ARROW_RIGHT)
        {
            if (cur_count > 0 && cur_sel < cur_count)
            {
                join_path(cur_path, cur_entries[cur_sel].name, tmp_path, sizeof(tmp_path));
                if (cur_entries[cur_sel].is_dir)
                    jump_to(tmp_path);
                else
                {
                    viewing_file = 1;
                    view_scroll = 0;
                }
            }
        }
        else if (ch == 'n')
        {
            input_mkdir = 1;
            input_len = 0;
            input_buf[0] = '\0';
        }
        else if (ch == 'r')
        {
            status_msg = "Refreshed";
            reload_dir();
        }
        else if (ch == '/')
            jump_to("/");
        else if (ch == 'u')
            jump_to("/Users");
        else if (ch == 'v')
            jump_to("/Volumes/Disk0");
        else if (ch == 't')
            jump_to("/Temp");
        else if (ch == 'd')
            jump_to("/Devices");

        render();
    }
}
