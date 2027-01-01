/* BROWSER.PMD - Lightweight TUI document/web browser for proOS (Ring 3).
 *
 * Supports:
 *   - Built-in pages: about:proos, about:help, about:sys
 *   - Local files & HTML: file:///Volumes/Disk0/README.TXT, file:///Users/...
 *   - Simple HTML renderer (strips tags, extracts <title>, <h1>-<h3>,
 *     <li>, <p>, <br>, and numbered <a href="..."> links [1]..[9])
 *   - History stack (Back 'b', Forward 'f'), Reload 'r', URL bar 'g'
 *   - Remote HTTP/1.0 pages through the kernel TCP stack (pmd_net_http)
 *   - Bare hostnames like example.com default to http://
 *   - HTTPS shows an honest message (proOS has no TLS stack yet)
 */
#include "sdk/proos.h"

#define BR_URL_CAP 128u
#define BR_RAW_CAP 4096u
#define BR_TEXT_CAP 4096u
#define BR_MAX_LINKS 9u
#define BR_HIST_MAX 12u
#define BR_VIEW_ROWS 16u
#define BR_BOOKMARK_CAP 8u
#define BR_BOOKMARK_PATH "/Temp/BOOKMARKS.TXT"
#define BR_SEARCH_CAP 64u

static char cur_url[BR_URL_CAP];
static char url_input[BR_URL_CAP];
static uint32_t url_input_len;
static int editing_url;

static char page_title[48];
static char raw_buf[BR_RAW_CAP];
static char text_buf[BR_TEXT_CAP];
static char frame_buf[4096];
static char links[BR_MAX_LINKS][BR_URL_CAP];
static uint32_t link_count;

static char history[BR_HIST_MAX][BR_URL_CAP];
static uint32_t hist_count;
static uint32_t hist_index;
static uint32_t scroll_row;
static const char *status_msg = "OK";

/* Bookmarks: simple file-backed list (title + url per line, tab separated). */
static char bookmark_titles[BR_BOOKMARK_CAP][40];
static char bookmark_urls[BR_BOOKMARK_CAP][BR_URL_CAP];
static uint32_t bookmark_count;

/* Find-in-page state. */
static char search_term[BR_SEARCH_CAP];
static uint32_t search_len;
static int search_active;
static int editing_search;
static uint32_t search_match_row; /* row of the last match, -1 if none */

static uint32_t s_len(const char *s)
{
    uint32_t n = 0;
    while (s[n])
        ++n;
    return n;
}

static void s_copy(char *dst, uint32_t cap, const char *src)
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

static int s_eq(const char *a, const char *b)
{
    uint32_t i = 0;
    while (a[i] && b[i] && a[i] == b[i])
        ++i;
    return a[i] == '\0' && b[i] == '\0';
}

static int s_starts(const char *s, const char *p)
{
    uint32_t i = 0;
    while (p[i])
    {
        if (s[i] != p[i])
            return 0;
        ++i;
    }
    return 1;
}

static void s_concat(char *dst, uint32_t cap, const char *a, const char *b)
{
    uint32_t pos = 0;
    if (!cap)
        return;
    while (*a && pos + 1u < cap)
        dst[pos++] = *a++;
    while (*b && pos + 1u < cap)
        dst[pos++] = *b++;
    dst[pos] = '\0';
}

static void normalize_url(const char *input, char *out, uint32_t cap)
{
    const char *p = input;
    while (*p == ' ' || *p == '\t')
        ++p;
    uint32_t len = s_len(p);
    while (len > 0 && (p[len - 1u] == ' ' || p[len - 1u] == '\t'))
        --len;
    char trimmed[BR_URL_CAP];
    uint32_t copy = len < sizeof(trimmed) - 1u ? len : sizeof(trimmed) - 1u;
    for (uint32_t i = 0; i < copy; ++i)
        trimmed[i] = p[i];
    trimmed[copy] = '\0';

    if (copy == 0 || s_starts(trimmed, "about:") ||
        s_starts(trimmed, "file://") || s_starts(trimmed, "http://") ||
        s_starts(trimmed, "https://"))
        s_copy(out, cap, trimmed);
    else if (trimmed[0] == '/')
    {
        s_copy(out, cap, "file://");
        s_concat(out, cap, out, trimmed);
    }
    else
    {
        s_copy(out, cap, "http://");
        s_concat(out, cap, out, trimmed);
    }
}

static char to_lower(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char)(c + ('a' - 'A'));
    return c;
}

static int tag_matches(const char *tag, const char *name)
{
    uint32_t i = 0;
    while (name[i])
    {
        if (to_lower(tag[i]) != name[i])
            return 0;
        ++i;
    }
    return tag[i] == '\0' || tag[i] == ' ' || tag[i] == '\t' || tag[i] == '>';
}

static void append_text(char *dst, uint32_t *pos, uint32_t cap, const char *src)
{
    while (*src && *pos + 1u < cap)
        dst[(*pos)++] = *src++;
    dst[*pos] = '\0';
}

static void append_ch(char *dst, uint32_t *pos, uint32_t cap, char ch)
{
    if (*pos + 1u < cap)
    {
        dst[(*pos)++] = ch;
        dst[*pos] = '\0';
    }
}

static char decode_entity(const char *s, uint32_t *consumed)
{
    static const struct { const char *name; char ch; } map[] = {
        { "amp;",  '&'  },
        { "lt;",   '<'  },
        { "gt;",   '>'  },
        { "quot;", '"'  },
        { "apos;", '\'' },
        { "nbsp;", ' '  },
    };
    for (uint32_t k = 0; k < sizeof(map) / sizeof(map[0]); ++k)
    {
        if (s_starts(s, map[k].name))
        {
            *consumed = s_len(map[k].name);
            return map[k].ch;
        }
    }
    *consumed = 0;
    return '&';
}

/* ---- bookmarks ---------------------------------------------------------- */

static int bookmark_find(const char *url)
{
    for (uint32_t k = 0; k < bookmark_count; ++k)
        if (s_eq(bookmark_urls[k], url))
            return (int)k;
    return -1;
}

static void bookmark_save(void)
{
    char buf[512];
    uint32_t pos = 0;
    for (uint32_t k = 0; k < bookmark_count; ++k)
    {
        const char *t = bookmark_titles[k];
        const char *u = bookmark_urls[k];
        while (*t && pos + 1u < sizeof(buf))
            buf[pos++] = *t++;
        buf[pos++] = '\t';
        while (*u && pos + 1u < sizeof(buf))
            buf[pos++] = *u++;
        buf[pos++] = '\n';
    }
    buf[pos] = '\0';
    (void)pmd_file_write(BR_BOOKMARK_PATH, buf, pos);
}

static void bookmark_load(void)
{
    char buf[512];
    int32_t rc = pmd_file_read(BR_BOOKMARK_PATH, buf, sizeof(buf) - 1u);
    if (rc < 0)
        return;
    buf[rc] = '\0';
    bookmark_count = 0;
    uint32_t i = 0;
    while (buf[i] && bookmark_count < BR_BOOKMARK_CAP)
    {
        /* title */
        uint32_t tp = 0;
        while (buf[i] && buf[i] != '\t' && tp + 1u < sizeof(bookmark_titles[0]))
            bookmark_titles[bookmark_count][tp++] = buf[i++];
        bookmark_titles[bookmark_count][tp] = '\0';
        if (buf[i] == '\t')
            ++i;
        /* url */
        uint32_t up = 0;
        while (buf[i] && buf[i] != '\n' && up + 1u < sizeof(bookmark_urls[0]))
            bookmark_urls[bookmark_count][up++] = buf[i++];
        bookmark_urls[bookmark_count][up] = '\0';
        if (buf[i] == '\n')
            ++i;
        ++bookmark_count;
    }
}

/* ---- find in page ------------------------------------------------------- */

/* Returns the row index of the next match of search_term in text_buf,
 * starting at start_row and moving in dir (+1 forward, -1 backward),
 * or -1 if no match. */
static int find_next_match(int start_row, int dir)
{
    if (search_len == 0 || !text_buf[0])
        return -1;
    uint32_t lines = 1;
    for (uint32_t i = 0; text_buf[i]; ++i)
        if (text_buf[i] == '\n')
            ++lines;
    int row = start_row;
    for (uint32_t tries = 0; tries < lines; ++tries)
    {
        if (row < 0)
            row = (int)lines - 1;
        else if ((uint32_t)row >= lines)
            row = 0;
        /* Extract the line text. */
        uint32_t i = 0;
        uint32_t r = 0;
        while (text_buf[i] && r < (uint32_t)row)
        {
            if (text_buf[i] == '\n')
                ++r;
            ++i;
        }
        char line[128];
        uint32_t lp = 0;
        while (text_buf[i] && text_buf[i] != '\n' && lp + 1u < sizeof(line))
            line[lp++] = text_buf[i++];
        line[lp] = '\0';
        /* Case-insensitive substring search. */
        uint32_t li = 0;
        while (line[li])
        {
            uint32_t k = 0;
            while (k < search_len &&
                   line[li + k] &&
                   (line[li + k] == search_term[k] ||
                    (line[li + k] >= 'A' && line[li + k] <= 'Z' &&
                     line[li + k] + 32 == search_term[k]) ||
                    (search_term[k] >= 'A' && search_term[k] <= 'Z' &&
                     search_term[k] + 32 == line[li + k])))
                ++k;
            if (k == search_len)
                return row;
            ++li;
        }
        row += dir;
    }
    return -1;
}

static void render_html_to_text(const char *html)
{
    uint32_t i = 0;
    uint32_t out = 0;
    int in_title = 0;
    uint32_t tpos = 0;
    int last_space = 1;
    uint32_t col = 0;

    text_buf[0] = '\0';
    page_title[0] = '\0';
    link_count = 0;

    while (html[i] && out + 8u < sizeof(text_buf))
    {
        if (html[i] == '<')
        {
            ++i;
            char tag[128];
            uint32_t tn = 0;
            while (html[i] && html[i] != '>')
            {
                if (tn + 1u < sizeof(tag))
                    tag[tn++] = html[i];
                ++i;
            }
            if (html[i] == '>')
                ++i;
            tag[tn] = '\0';

            if (tag_matches(tag, "title"))
                in_title = 1;
            else if (tag_matches(tag, "/title"))
                in_title = 0;
            else if (tag_matches(tag, "hr"))
            {
                if (out > 0 && text_buf[out - 1u] != '\n')
                    append_ch(text_buf, &out, sizeof(text_buf), '\n');
                for (uint32_t r = 0; r < 40u; ++r)
                    append_ch(text_buf, &out, sizeof(text_buf), '-');
                append_ch(text_buf, &out, sizeof(text_buf), '\n');
                col = 0;
                last_space = 1;
            }
            else if (tag_matches(tag, "br") || tag_matches(tag, "/p") ||
                     tag_matches(tag, "/h1") || tag_matches(tag, "/h2") ||
                     tag_matches(tag, "/h3") || tag_matches(tag, "/li"))
            {
                if (tag_matches(tag, "/h1") || tag_matches(tag, "/h2"))
                    append_text(text_buf, &out, sizeof(text_buf), " ===");
                append_ch(text_buf, &out, sizeof(text_buf), '\n');
                col = 0;
                last_space = 1;
            }
            else if (tag_matches(tag, "h1") || tag_matches(tag, "h2"))
            {
                if (out > 0 && text_buf[out - 1u] != '\n')
                    append_ch(text_buf, &out, sizeof(text_buf), '\n');
                append_text(text_buf, &out, sizeof(text_buf), "=== ");
                col = 4u;
                last_space = 1;
            }
            else if (tag_matches(tag, "h3"))
            {
                if (out > 0 && text_buf[out - 1u] != '\n')
                    append_ch(text_buf, &out, sizeof(text_buf), '\n');
                append_text(text_buf, &out, sizeof(text_buf), "## ");
                col = 3u;
                last_space = 1;
            }
            else if (tag_matches(tag, "li"))
            {
                append_text(text_buf, &out, sizeof(text_buf), " * ");
                col = 3u;
                last_space = 1;
            }
            else if (tag_matches(tag, "p"))
            {
                if (out > 0 && text_buf[out - 1u] != '\n')
                    append_ch(text_buf, &out, sizeof(text_buf), '\n');
                append_ch(text_buf, &out, sizeof(text_buf), '\n');
                col = 0;
                last_space = 1;
            }
            else if (tag_matches(tag, "blockquote"))
            {
                if (out > 0 && text_buf[out - 1u] != '\n')
                    append_ch(text_buf, &out, sizeof(text_buf), '\n');
                append_text(text_buf, &out, sizeof(text_buf), "> ");
                col = 2u;
                last_space = 1;
            }
            else if (tag_matches(tag, "pre") || tag_matches(tag, "code"))
            {
                if (out > 0 && text_buf[out - 1u] != '\n')
                    append_ch(text_buf, &out, sizeof(text_buf), '\n');
                append_text(text_buf, &out, sizeof(text_buf), "| ");
                col = 2u;
                last_space = 1;
            }
            else if (tag_matches(tag, "/pre") || tag_matches(tag, "/code"))
            {
                append_ch(text_buf, &out, sizeof(text_buf), '\n');
                col = 0;
                last_space = 1;
            }
            else if (tag_matches(tag, "table") || tag_matches(tag, "tr") ||
                     tag_matches(tag, "td") || tag_matches(tag, "th"))
            {
                if (out > 0 && text_buf[out - 1u] != '\n')
                    append_ch(text_buf, &out, sizeof(text_buf), '\n');
                append_text(text_buf, &out, sizeof(text_buf), "  | ");
                col += 4u;
                last_space = 1;
            }
            else if (tag_matches(tag, "div") || tag_matches(tag, "span") ||
                     tag_matches(tag, "center") || tag_matches(tag, "font"))
            {
                /* Block-level / inline containers: no visible markup. */
            }
            else if (tag_matches(tag, "a") && link_count < BR_MAX_LINKS)
            {
                const char *h = tag;
                while (*h)
                {
                    if (to_lower(h[0]) == 'h' && to_lower(h[1]) == 'r' &&
                        to_lower(h[2]) == 'e' && to_lower(h[3]) == 'f' && h[4] == '=')
                    {
                        h += 5;
                        char quote = (*h == '"' || *h == '\'') ? *h++ : 0;
                        uint32_t lp = 0;
                        while (*h && (quote ? *h != quote : *h != ' ') &&
                               lp + 1u < BR_URL_CAP)
                            links[link_count][lp++] = *h++;
                        links[link_count][lp] = '\0';
                        append_ch(text_buf, &out, sizeof(text_buf), '[');
                        append_ch(text_buf, &out, sizeof(text_buf), (char)('1' + link_count));
                        append_ch(text_buf, &out, sizeof(text_buf), ']');
                        col += 3u;
                        ++link_count;
                        break;
                    }
                    ++h;
                }
            }
            continue;
        }

        char c = html[i++];
        if (c == '&')
        {
            uint32_t consumed = 0;
            c = decode_entity(html + i, &consumed);
            i += consumed;
        }
        if (in_title)
        {
            if (tpos + 1u < sizeof(page_title) && c >= 0x20 && c <= 0x7E)
            {
                page_title[tpos++] = c;
                page_title[tpos] = '\0';
            }
            continue;
        }
        if (c == '\r')
            continue;
        if (c == '\n' || c == ' ' || c == '\t')
        {
            if (!last_space)
            {
                if (col >= 58u)
                {
                    append_ch(text_buf, &out, sizeof(text_buf), '\n');
                    col = 0;
                }
                else
                {
                    append_ch(text_buf, &out, sizeof(text_buf), ' ');
                    ++col;
                }
                last_space = 1;
            }
            continue;
        }
        if (c >= 0x20 && c <= 0x7E)
        {
            if (col >= 60u)
            {
                append_ch(text_buf, &out, sizeof(text_buf), '\n');
                col = 0;
            }
            append_ch(text_buf, &out, sizeof(text_buf), c);
            ++col;
            last_space = 0;
        }
    }

    /* Classic Lynx-style References table at the bottom of the document. */
    if (link_count > 0 && out + 32u < sizeof(text_buf))
    {
        append_text(text_buf, &out, sizeof(text_buf), "\nReferences:\n");
        for (uint32_t k = 0; k < link_count && out + 16u < sizeof(text_buf); ++k)
        {
            append_text(text_buf, &out, sizeof(text_buf), " [");
            append_ch(text_buf, &out, sizeof(text_buf), (char)('1' + k));
            append_text(text_buf, &out, sizeof(text_buf), "] ");
            append_text(text_buf, &out, sizeof(text_buf), links[k]);
            append_ch(text_buf, &out, sizeof(text_buf), '\n');
        }
    }
}

static void load_url(const char *url, int push_hist)
{
    char normalized[BR_URL_CAP];
    normalize_url(url, normalized, sizeof(normalized));
    url = normalized;
    s_copy(cur_url, sizeof(cur_url), url);
    scroll_row = 0;
    link_count = 0;
    status_msg = "OK";

    if (push_hist)
    {
        if (hist_count > hist_index + 1u)
            hist_count = hist_index + 1u;
        if (hist_count < BR_HIST_MAX)
        {
            s_copy(history[hist_count], BR_URL_CAP, url);
            hist_index = hist_count++;
        }
        else
        {
            for (uint32_t i = 1u; i < BR_HIST_MAX; ++i)
                s_copy(history[i - 1u], BR_URL_CAP, history[i]);
            s_copy(history[BR_HIST_MAX - 1u], BR_URL_CAP, url);
            hist_index = BR_HIST_MAX - 1u;
        }
    }

    if (s_eq(url, "about:proos") || s_eq(url, ""))
    {
        s_copy(cur_url, sizeof(cur_url), "about:proos");
        render_html_to_text(
            "<title>proOS Browser</title>"
            "<h1>Welcome to proOS Browser</h1>"
            "<p>Lightweight Ring 3 PMD document and HTML browser.</p><br>"
            "<h2>Bookmarks</h2>"
            "<li><a href=\"about:sys\">System &amp; Graphics Info</a></li>"
            "<li><a href=\"about:help\">Keyboard Shortcuts &amp; Help</a></li>"
            "<li><a href=\"file:///Volumes/Disk0/README.TXT\">Disk0 README.TXT</a></li>"
            "<br><p>Press 1-3 to follow a link, g to open a URL, s to find in page, m to bookmark.</p>");
        return;
    }

    if (s_eq(url, "about:help"))
    {
        render_html_to_text(
            "<title>Browser Help</title>"
            "<h1>Controls</h1>"
            "<li>g - edit URL / open file:// or about: page</li>"
            "<li>O - open a local file path</li>"
            "<li>1-9 - follow numbered link on page</li>"
            "<li>b / f - back / forward in history</li>"
            "<li>j / k or Up/Down - scroll page</li>"
            "<li>r - reload current URL</li>"
            "<li>s - find in page (n / N for next / prev match)</li>"
            "<li>m - add current page to bookmarks</li>"
            "<li>M - show bookmarks (1-9 to open one)</li>"
            "<li>S - save page to /Temp/PAGE.TXT</li>"
            "<li>c - clear search</li>"
            "<li>q / Esc - quit browser</li><br>"
            "<p><a href=\"about:proos\">Back to Home</a></p>");
        return;
    }

    if (s_eq(url, "about:sys"))
    {
        render_html_to_text(
            "<title>System Info</title>"
            "<h1>proOS Runtime</h1>"
            "<li>Arch: i686-elf protected mode (Ring 0 / Ring 3)</li>"
            "<li>Graphics: Virtio-GPU 2D double-buffered + VBE fallback</li>"
            "<li>Apps: PMD bundles (hello, editor, terminal, files, browser)</li>"
            "<li>Run 'about' in shell for live CPU, RAM, Disk, FPS stats.</li><br>"
            "<p><a href=\"about:proos\">Back to Home</a></p>");
        char netinfo[320];
        int32_t nlen = pmd_net_info(netinfo, sizeof(netinfo));
        if (nlen > 0)
        {
            uint32_t npos = s_len(text_buf);
            append_text(text_buf, &npos, sizeof(text_buf), "\nNetwork interface:\n");
            append_text(text_buf, &npos, sizeof(text_buf), netinfo);
        }
        return;
    }

    if (s_starts(url, "file://"))
    {
        const char *path = url + 7;
        int32_t rc = pmd_file_read(path, raw_buf, sizeof(raw_buf) - 1u);
        if (rc < 0)
        {
            s_copy(page_title, sizeof(page_title), "Not Found");
            s_copy(text_buf, sizeof(text_buf),
                   "Could not open local file.\nCheck the path and try again.\n");
            status_msg = "File not found";
            return;
        }
        raw_buf[rc] = '\0';
        /* Check if it looks like HTML; otherwise show raw plain text. */
        int looks_html = 0;
        for (int32_t i = 0; i < rc; ++i)
        {
            if (raw_buf[i] == '<')
            {
                looks_html = 1;
                break;
            }
        }
        if (looks_html)
            render_html_to_text(raw_buf);
        else
        {
            s_copy(page_title, sizeof(page_title), path);
            s_copy(text_buf, sizeof(text_buf), raw_buf);
        }
        status_msg = "Loaded file";
        return;
    }

    if (s_starts(url, "https://"))
    {
        s_copy(page_title, sizeof(page_title), "HTTPS");
        s_copy(text_buf, sizeof(text_buf),
               "HTTPS is not supported yet.\n"
               "proOS has no TLS stack. Use an http:// URL,\n"
               "file:///path, or about:proos.\n");
        status_msg = "HTTPS unsupported";
        return;
    }

    if (s_starts(url, "http://"))
    {
        int32_t status = 0;
        int32_t n = pmd_net_http(url, raw_buf, sizeof(raw_buf), &status);
        if (n < 0)
        {
            s_copy(page_title, sizeof(page_title), "Network Error");
            switch (n)
            {
            case PMD_NET_ERR_NO_NIC:
                s_copy(text_buf, sizeof(text_buf),
                       "No network card or interface found.\n"
                       "The kernel needs eth0 (e1000) and a DHCP lease.\n");
                status_msg = "No network interface";
                break;
            case PMD_NET_ERR_HTTPS:
                s_copy(text_buf, sizeof(text_buf),
                       "HTTPS is not supported yet.\nproOS has no TLS stack.\n");
                status_msg = "HTTPS unsupported";
                break;
            case PMD_NET_ERR_REDIRECT:
                s_copy(text_buf, sizeof(text_buf),
                       "The site redirected to HTTPS.\n"
                       "HTTPS is not supported yet because proOS has no TLS stack.\n");
                status_msg = "Redirect to HTTPS";
                break;
            case PMD_NET_ERR_DNS:
                s_copy(text_buf, sizeof(text_buf),
                       "DNS lookup failed.\nCheck the DHCP lease and DNS server with 'net list'.\n");
                status_msg = "DNS failed";
                break;
            case PMD_NET_ERR_CONNECT:
                s_copy(text_buf, sizeof(text_buf),
                       "Could not connect to the server.\nCheck the address or try a site that allows HTTP.\n");
                status_msg = "Connection failed";
                break;
            case PMD_NET_ERR_BUSY:
                s_copy(text_buf, sizeof(text_buf),
                       "The network stack is busy.\nClose another network window and retry.\n");
                status_msg = "Network busy";
                break;
            case PMD_NET_ERR_MEM:
                s_copy(text_buf, sizeof(text_buf),
                       "The page is too large or memory is low.\n");
                status_msg = "Page too large";
                break;
            case PMD_NET_ERR_ARGS:
                s_copy(text_buf, sizeof(text_buf),
                       "Bad URL.\nTry http://example.com or file:///Volumes/Disk0/README.TXT\n");
                status_msg = "Bad URL";
                break;
            default:
                s_copy(text_buf, sizeof(text_buf),
                       "HTTP request failed.\nCheck 'net list' in the shell for interface status.\n");
                status_msg = "HTTP failed";
                break;
            }
            return;
        }

        raw_buf[n] = '\0';
        if (n == 0)
        {
            s_copy(page_title, sizeof(page_title), "Empty Page");
            s_copy(text_buf, sizeof(text_buf), "The server returned an empty response.\n");
            status_msg = "Empty response";
            return;
        }

        int looks_html = 0;
        for (int32_t i = 0; i < n; ++i)
        {
            if (raw_buf[i] == '<')
            {
                looks_html = 1;
                break;
            }
        }
        if (looks_html)
            render_html_to_text(raw_buf);
        else
        {
            s_copy(page_title, sizeof(page_title), "HTTP Page");
            s_copy(text_buf, sizeof(text_buf), raw_buf);
        }
        status_msg = "Loaded HTTP";
        return;
    }

    s_copy(page_title, sizeof(page_title), "Unknown URL");
    s_copy(text_buf, sizeof(text_buf),
           "Unsupported URL scheme.\nTry: about:proos, about:help, about:sys,\n"
           "or file:///Volumes/Disk0/README.TXT\n");
    status_msg = "Bad URL";
}

static void render_page(void)
{
    uint32_t pos = 0;
    frame_buf[0] = '\0';

    append_text(frame_buf, &pos, sizeof(frame_buf), "BROWSER ");
    if (editing_url)
    {
        append_text(frame_buf, &pos, sizeof(frame_buf), "[");
        append_text(frame_buf, &pos, sizeof(frame_buf), url_input);
        append_text(frame_buf, &pos, sizeof(frame_buf), "_]\n");
    }
    else
    {
        append_text(frame_buf, &pos, sizeof(frame_buf), "[");
        append_text(frame_buf, &pos, sizeof(frame_buf), cur_url);
        append_text(frame_buf, &pos, sizeof(frame_buf), "]\n");
    }

    for (uint32_t i = 0; i < 62u; ++i)
        append_ch(frame_buf, &pos, sizeof(frame_buf), '-');
    append_ch(frame_buf, &pos, sizeof(frame_buf), '\n');

    /* Keep the view inside the page: count lines and clamp scroll_row. */
    uint32_t total_lines = 1u;
    for (uint32_t n = 0; text_buf[n]; ++n)
        if (text_buf[n] == '\n')
            ++total_lines;
    uint32_t max_scroll = total_lines > BR_VIEW_ROWS ? total_lines - BR_VIEW_ROWS : 0u;
    if (scroll_row > max_scroll)
        scroll_row = max_scroll;

    /* Slice text_buf starting at scroll_row. */
    uint32_t i = 0;
    uint32_t row = 0;
    while (text_buf[i] && row < scroll_row)
    {
        if (text_buf[i] == '\n')
            ++row;
        ++i;
    }
    for (uint32_t r = 0; r < BR_VIEW_ROWS; ++r)
    {
        uint32_t col = 0;
        while (text_buf[i] && text_buf[i] != '\n' && col < 62u)
        {
            append_ch(frame_buf, &pos, sizeof(frame_buf), text_buf[i++]);
            ++col;
        }
        if (text_buf[i] == '\n')
            ++i;
        append_ch(frame_buf, &pos, sizeof(frame_buf), '\n');
    }

    for (uint32_t k = 0; k < 62u; ++k)
        append_ch(frame_buf, &pos, sizeof(frame_buf), '-');
    append_ch(frame_buf, &pos, sizeof(frame_buf), '\n');
    append_text(frame_buf, &pos, sizeof(frame_buf), status_msg);
    if (search_active)
    {
        append_text(frame_buf, &pos, sizeof(frame_buf), " [find:");
        append_text(frame_buf, &pos, sizeof(frame_buf), search_term);
        append_text(frame_buf, &pos, sizeof(frame_buf), "]");
    }
    if (bookmark_count > 0)
    {
        append_text(frame_buf, &pos, sizeof(frame_buf), " [");
        append_ch(frame_buf, &pos, sizeof(frame_buf), (char)('0' + bookmark_count));
        append_text(frame_buf, &pos, sizeof(frame_buf), " bm]");
    }
    append_text(frame_buf, &pos, sizeof(frame_buf), " | g:url 1-9:link b/f:hist r:rel s:find m:bm O:file q:exit\n");

    pmd_tty_clear();
    (void)pmd_write(frame_buf, pos);
}

int main(void)
{
    struct pmd_key_event ev;
    bookmark_load();
    load_url("about:proos", 1);
    render_page();

    for (;;)
    {
        if (pmd_tty_read_wait(&ev) < 0)
            pmd_exit(1);
        char ch = (char)ev.ch;
        uint32_t code = ev.code;

        if (editing_url)
        {
            if (code == PMD_KEY_ESCAPE)
            {
                editing_url = 0;
            }
            else if (ch == '\r' || ch == '\n')
            {
                url_input[url_input_len] = '\0';
                editing_url = 0;
                if (url_input_len > 0)
                    load_url(url_input, 1);
            }
            else if ((ch == '\b' || ch == 0x7F) && url_input_len > 0)
            {
                url_input[--url_input_len] = '\0';
            }
            else if (ch >= 0x20 && ch <= 0x7E && url_input_len + 1u < BR_URL_CAP)
            {
                url_input[url_input_len++] = ch;
                url_input[url_input_len] = '\0';
            }
            render_page();
            continue;
        }

        if (editing_search)
        {
            if (code == PMD_KEY_ESCAPE)
            {
                editing_search = 0;
                search_active = 0;
            }
            else if (ch == '\r' || ch == '\n')
            {
                search_term[search_len] = '\0';
                editing_search = 0;
                search_active = 1;
                int match = find_next_match((int)scroll_row, 1);
                if (match >= 0)
                {
                    scroll_row = (uint32_t)match;
                    search_match_row = (uint32_t)match;
                    status_msg = "Found";
                }
                else
                {
                    status_msg = "Not found";
                }
            }
            else if ((ch == '\b' || ch == 0x7F) && search_len > 0)
            {
                search_term[--search_len] = '\0';
            }
            else if (ch >= 0x20 && ch <= 0x7E && search_len + 1u < BR_SEARCH_CAP)
            {
                search_term[search_len++] = ch;
                search_term[search_len] = '\0';
            }
            render_page();
            continue;
        }

        if (ch == 'q' || code == PMD_KEY_ESCAPE)
            pmd_exit(0);
        else if (ch == 'g')
        {
            editing_url = 1;
            s_copy(url_input, sizeof(url_input), cur_url);
            url_input_len = s_len(url_input);
        }
        else if (ch == 'r')
            load_url(cur_url, 0);
        else if (ch == 'b' && hist_index > 0)
            load_url(history[--hist_index], 0);
        else if (ch == 'f' && hist_index + 1u < hist_count)
            load_url(history[++hist_index], 0);
        else if (ch == 'j' || code == PMD_KEY_ARROW_DOWN)
            ++scroll_row;
        else if ((ch == 'k' || code == PMD_KEY_ARROW_UP) && scroll_row > 0)
            --scroll_row;
        else if (ch >= '1' && ch <= '9')
        {
            uint32_t idx = (uint32_t)(ch - '1');
            if (idx < link_count && links[idx][0])
                load_url(links[idx], 1);
        }
        else if (ch == 's')
        {
            editing_search = 1;
            search_len = 0;
            search_term[0] = '\0';
            search_active = 0;
            status_msg = "Find:";
        }
        else if (ch == 'n' && search_active)
        {
            int match = find_next_match((int)search_match_row + 1, 1);
            if (match >= 0)
            {
                scroll_row = (uint32_t)match;
                search_match_row = (uint32_t)match;
                status_msg = "Found";
            }
            else
            {
                status_msg = "Not found";
            }
        }
        else if (ch == 'N' && search_active)
        {
            int match = find_next_match((int)search_match_row > 0 ? (int)search_match_row - 1 : 0, -1);
            if (match >= 0)
            {
                scroll_row = (uint32_t)match;
                search_match_row = (uint32_t)match;
                status_msg = "Found";
            }
            else
            {
                status_msg = "Not found";
            }
        }
        else if (ch == 'S')
        {
            const char *save_path = "/Temp/PAGE.TXT";
            if (pmd_file_write(save_path, text_buf, s_len(text_buf)) >= 0)
                status_msg = "Saved to /Temp/PAGE.TXT";
            else
                status_msg = "Save failed";
        }
        else if (ch == 'm')
        {
            if (bookmark_count < BR_BOOKMARK_CAP && bookmark_find(cur_url) < 0)
            {
                s_copy(bookmark_titles[bookmark_count], sizeof(bookmark_titles[0]),
                       page_title[0] ? page_title : cur_url);
                s_copy(bookmark_urls[bookmark_count], sizeof(bookmark_urls[0]), cur_url);
                ++bookmark_count;
                bookmark_save();
                status_msg = "Bookmark added";
            }
            else
            {
                status_msg = "Bookmark exists or list full";
            }
        }
        else if (ch == 'M')
        {
            /* Show bookmarks list inline. */
            uint32_t pos2 = 0;
            frame_buf[0] = '\0';
            append_text(frame_buf, &pos2, sizeof(frame_buf), "BOOKMARKS\n");
            for (uint32_t k = 0; k < 62u; ++k)
                append_ch(frame_buf, &pos2, sizeof(frame_buf), '-');
            append_ch(frame_buf, &pos2, sizeof(frame_buf), '\n');
            if (bookmark_count == 0)
                append_text(frame_buf, &pos2, sizeof(frame_buf), "(none)\n");
            else
            {
                for (uint32_t k = 0; k < bookmark_count; ++k)
                {
                    append_ch(frame_buf, &pos2, sizeof(frame_buf), (char)('1' + k));
                    append_text(frame_buf, &pos2, sizeof(frame_buf), ". ");
                    append_text(frame_buf, &pos2, sizeof(frame_buf), bookmark_titles[k]);
                    append_text(frame_buf, &pos2, sizeof(frame_buf), "\n  ");
                    append_text(frame_buf, &pos2, sizeof(frame_buf), bookmark_urls[k]);
                    append_ch(frame_buf, &pos2, sizeof(frame_buf), '\n');
                }
            }
            append_ch(frame_buf, &pos2, sizeof(frame_buf), '\n');
            append_text(frame_buf, &pos2, sizeof(frame_buf), "1-9:open m:add q:back\n");
            pmd_tty_clear();
            (void)pmd_write(frame_buf, pos2);
            for (;;)
            {
                if (pmd_tty_read_wait(&ev) < 0)
                    pmd_exit(1);
                ch = (char)ev.ch;
                code = ev.code;
                if (ch == 'q' || code == PMD_KEY_ESCAPE)
                    break;
                if (ch >= '1' && ch <= '9')
                {
                    uint32_t bidx = (uint32_t)(ch - '1');
                    if (bidx < bookmark_count && bookmark_urls[bidx][0])
                    {
                        load_url(bookmark_urls[bidx], 1);
                        render_page();
                        goto after_bookmarks;
                    }
                }
                if (ch == 'm')
                {
                    if (bookmark_count < BR_BOOKMARK_CAP && bookmark_find(cur_url) < 0)
                    {
                        s_copy(bookmark_titles[bookmark_count], sizeof(bookmark_titles[0]),
                               page_title[0] ? page_title : cur_url);
                        s_copy(bookmark_urls[bookmark_count], sizeof(bookmark_urls[0]), cur_url);
                        ++bookmark_count;
                        bookmark_save();
                        status_msg = "Bookmark added";
                    }
                }
            }
        after_bookmarks:
            render_page();
        }
        else if (ch == 'O')
        {
            editing_url = 1;
            url_input[0] = '\0';
            url_input_len = 0;
            status_msg = "Open file:// or about: page";
        }
        else if (ch == 'c')
        {
            search_active = 0;
            search_len = 0;
            search_term[0] = '\0';
            status_msg = "Search cleared";
        }
        render_page();
    }
}
