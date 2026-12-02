#include "browser.h"
#include "../../include/desktop.h"
#include "../../include/gfx.h"
#include "../../include/keyboard.h"
#include "../../include/net.h"
#include "../net/http_client.h"
#include "../net/tls_client.h"
#include "../../include/task.h"
#include "../../include/rtl8139.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#define BROWSER_URL_CAP       256u
#define BROWSER_RESPONSE_CAP  32768u
#define BROWSER_TEXT_CAP      16384u
#define BROWSER_LINK_CAP      48u
#define BROWSER_HISTORY_CAP   12u
#define BROWSER_TOOLBAR_H     30
#define BROWSER_STATUS_H      20
#define BROWSER_PAGE_TOP      58
#define BROWSER_LINE_H        16

#define BROWSER_BG            GFX_RGB(17, 22, 30)
#define BROWSER_TOOLBAR       GFX_RGB(29, 37, 49)
#define BROWSER_ADDRESS_BG    GFX_RGB(12, 17, 24)
#define BROWSER_TEXT          GFX_RGB(215, 222, 232)
#define BROWSER_MUTED         GFX_RGB(135, 148, 166)
#define BROWSER_LINK          GFX_RGB(104, 183, 255)
#define BROWSER_STATUS_BG     GFX_RGB(28, 36, 47)
#define BROWSER_ACCENT        GFX_RGB(82, 166, 232)
#define BROWSER_ERROR         GFX_RGB(245, 120, 110)

struct BrowserLink {
    uint32_t start;
    uint32_t end;
    char url[BROWSER_URL_CAP];
};

static Window_t *browser_window;
static char browser_url[BROWSER_URL_CAP] = "http://neverssl.com/";
static char browser_response[BROWSER_RESPONSE_CAP];
static char browser_text[BROWSER_TEXT_CAP];
static char browser_status[128] = "Ready - press Enter to load the address";
static struct BrowserLink browser_links[BROWSER_LINK_CAP];
static uint32_t browser_link_count;
static uint32_t browser_text_length;
static uint32_t browser_scroll;
static uint8_t browser_address_editing;
static uint8_t browser_address_replace;
static uint32_t browser_address_cursor;
static char browser_history[BROWSER_HISTORY_CAP][BROWSER_URL_CAP];
static uint32_t browser_history_count;
static int32_t browser_history_index = -1;
static volatile uint8_t browser_fetch_busy;
static volatile uint8_t browser_fetch_done;
static int browser_fetch_result;
static uint32_t browser_fetch_size;
static uint32_t browser_redirect_count;
static char browser_fetch_url[BROWSER_URL_CAP];

static void browser_invalidate(void)
{
    if (browser_window && !browser_window->closed)
        desktop_invalidate_rect(browser_window->x + 1, browser_window->y + 22,
                                browser_window->w - 2, browser_window->h - 23);
}

static int browser_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char browser_lower(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c + ('a' - 'A'));
    return c;
}

static int browser_match_tag(const char *tag, const char *name)
{
    while (*tag == '/' || *tag == ' ' || *tag == '\t') ++tag;
    while (*tag && *name) {
        if (browser_lower(*tag) != browser_lower(*name)) return 0;
        ++tag; ++name;
    }
    return *name == '\0' && (*tag == '\0' || browser_is_space(*tag) || *tag == '/');
}

static void browser_append_char(char c)
{
    if (browser_text_length + 1u >= sizeof(browser_text)) return;
    if (c == '\r') return;
    if (c == '\t') c = ' ';
    if (c == '\n') {
        if (!browser_text_length || browser_text[browser_text_length - 1u] != '\n')
            browser_text[browser_text_length++] = '\n';
        return;
    }
    if (c == ' ' && (!browser_text_length || browser_text[browser_text_length - 1u] == '\n' ||
                     browser_text[browser_text_length - 1u] == ' '))
        return;
    browser_text[browser_text_length++] = c;
}

static int browser_entity(const char *p, uint32_t *consumed, char *out)
{
    static const struct { const char *name; char value; } entities[] = {
        {"amp;", '&'}, {"lt;", '<'}, {"gt;", '>'}, {"quot;", '"'},
        {"apos;", '\''}, {"nbsp;", ' '}, {"mdash;", '-'}, {"ndash;", '-'},
        {"copy;", 'c'}, {"reg;", 'R'}
    };
    for (uint32_t i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
        uint32_t n = (uint32_t)strlen(entities[i].name);
        if (strncmp(p, entities[i].name, n) == 0) {
            *consumed = n; /* bytes following the ampersand */
            *out = entities[i].value;
            return 1;
        }
    }
    return 0;
}

static void browser_extract_href(const char *tag, char *out, uint32_t capacity)
{
    const char *p = tag;
    out[0] = '\0';
    while (*p && *p != ' ') ++p;
    while (*p) {
        const char *key;
        uint32_t key_length;
        while (*p == ' ' || *p == '\t' || *p == '/') ++p;
        if (!*p) break;
        key = p;
        while (*p && *p != '=' && *p != ' ' && *p != '\t') ++p;
        key_length = (uint32_t)(p - key);
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '=') { while (*p && *p != ' ') ++p; continue; }
        ++p;
        while (*p == ' ' || *p == '\t') ++p;
        if (key_length == 4u && browser_lower(key[0]) == 'h' &&
            browser_lower(key[1]) == 'r' && browser_lower(key[2]) == 'e' &&
            browser_lower(key[3]) == 'f') {
            char quote = 0;
            uint32_t n = 0;
            if (*p == '"' || *p == '\'') quote = *p++;
            while (*p && (quote ? *p != quote : !browser_is_space(*p) && *p != '>')) {
                if (n + 1u < capacity) out[n++] = *p;
                ++p;
            }
            out[n] = '\0';
            return;
        }
        if (*p == '"' || *p == '\'') {
            char quote = *p++;
            while (*p && *p != quote) ++p;
            if (*p) ++p;
        } else {
            while (*p && !browser_is_space(*p)) ++p;
        }
    }
}

static void browser_add_link(uint32_t start, uint32_t end, const char *url)
{
    struct BrowserLink *link;
    if (!url || !url[0] || start >= end || browser_link_count >= BROWSER_LINK_CAP)
        return;
    link = &browser_links[browser_link_count++];
    link->start = start;
    link->end = end;
    strncpy(link->url, url, sizeof(link->url) - 1u);
    link->url[sizeof(link->url) - 1u] = '\0';
}

static void browser_parse_html(const char *html)
{
    uint32_t i = 0;
    int in_script = 0;
    int in_style = 0;
    int active_link = 0;
    uint32_t link_start = 0;
    char link_url[BROWSER_URL_CAP];

    browser_text_length = 0;
    browser_link_count = 0;
    browser_scroll = 0;
    browser_text[0] = '\0';
    link_url[0] = '\0';

    while (html[i] && browser_text_length + 2u < sizeof(browser_text)) {
        if (html[i] == '<') {
            char tag[192];
            uint32_t t = 0;
            int closing = html[i + 1u] == '/';
            ++i;
            if (closing) ++i;
            while (html[i] && html[i] != '>' && t + 1u < sizeof(tag))
                tag[t++] = html[i++];
            while (html[i] && html[i] != '>') ++i;
            if (html[i] == '>') ++i;
            tag[t] = '\0';

            if (browser_match_tag(tag, "script")) { in_script = closing ? 0 : 1; continue; }
            if (browser_match_tag(tag, "style")) { in_style = closing ? 0 : 1; continue; }
            if (in_script || in_style) continue;

            if (!closing && browser_match_tag(tag, "a")) {
                browser_extract_href(tag, link_url, sizeof(link_url));
                if (link_url[0]) { active_link = 1; link_start = browser_text_length; }
            } else if (closing && browser_match_tag(tag, "a")) {
                if (active_link) browser_add_link(link_start, browser_text_length, link_url);
                active_link = 0;
            }

            if (browser_match_tag(tag, "br") || browser_match_tag(tag, "p") ||
                browser_match_tag(tag, "div") || browser_match_tag(tag, "li") ||
                browser_match_tag(tag, "h1") || browser_match_tag(tag, "h2") ||
                browser_match_tag(tag, "h3") || browser_match_tag(tag, "tr") ||
                browser_match_tag(tag, "hr"))
                browser_append_char('\n');
            continue;
        }
        if (html[i] == '&') {
            uint32_t consumed = 0;
            char decoded;
            if (browser_entity(html + i + 1u, &consumed, &decoded)) {
                browser_append_char(decoded);
                i += consumed + 1u;
                continue;
            }
        }
        browser_append_char(html[i++]);
    }

    while (browser_text_length && (browser_text[browser_text_length - 1u] == ' ' ||
           browser_text[browser_text_length - 1u] == '\n'))
        --browser_text_length;
    browser_text[browser_text_length] = '\0';
}

static int browser_find_http_body(char *response, char **body)
{
    char *p;
    if (!response || !body) return -1;
    p = strstr(response, "\r\n\r\n");
    if (!p) {
        *body = response;
        return 0;
    }
    *p = '\0';
    *body = p + 4;
    return 0;
}

static int browser_header_value(const char *headers, const char *name, char *out, uint32_t capacity)
{
    const char *line = strstr(headers, "\r\n");
    uint32_t name_length = (uint32_t)strlen(name);
    if (!line) return -1;
    line += 2;
    while (*line) {
        const char *end = strstr(line, "\r\n");
        uint32_t line_length = end ? (uint32_t)(end - line) : (uint32_t)strlen(line);
        if (line_length > name_length && line[name_length] == ':' &&
            strncasecmp(line, name, name_length) == 0) {
            uint32_t p = name_length + 1u;
            uint32_t n = 0;
            while (p < line_length && (line[p] == ' ' || line[p] == '\t')) ++p;
            while (p < line_length && n + 1u < capacity) out[n++] = line[p++];
            out[n] = '\0';
            return 0;
        }
        if (!end) break;
        line = end + 2;
    }
    return -1;
}

static void browser_history_push(const char *url)
{
    if (browser_history_index >= 0 &&
        strcmp(browser_history[browser_history_index], url) == 0)
        return;
    if (browser_history_index + 1 < (int32_t)browser_history_count)
        browser_history_count = (uint32_t)(browser_history_index + 1);
    if (browser_history_count == BROWSER_HISTORY_CAP) {
        for (uint32_t i = 1; i < BROWSER_HISTORY_CAP; ++i)
            strcpy(browser_history[i - 1u], browser_history[i]);
        --browser_history_count;
        --browser_history_index;
    }
    strncpy(browser_history[browser_history_count], url, BROWSER_URL_CAP - 1u);
    browser_history[browser_history_count][BROWSER_URL_CAP - 1u] = '\0';
    browser_history_index = (int32_t)browser_history_count;
    ++browser_history_count;
}

static int browser_normalize_url(const char *input, char *out, uint32_t capacity)
{
    const char *start = input;
    const char *end;
    uint32_t length;
    if (!input || !out || capacity < 8u) return -1;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') ++start;
    end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' ||
                           end[-1] == '\r' || end[-1] == '\n')) --end;
    length = (uint32_t)(end - start);
    if (!length) return -1;
    if (strncmp(start, "http://", 7u) == 0 || strncmp(start, "https://", 8u) == 0) {
        if (length + 1u > capacity) return -1;
        memcpy(out, start, length);
        out[length] = '\0';
        return 0;
    }
    if (length + 8u > capacity) return -1;
    memcpy(out, "http://", 7u);
    memcpy(out + 7u, start, length);
    out[length + 7u] = '\0';
    return 0;
}

static void browser_fetch_task(void *arg)
{
    uint32_t size = 0;
    int result;
    (void)arg;
    result = ips_http_get(browser_fetch_url, browser_response,
                          sizeof(browser_response), &size);
    browser_fetch_size = size;
    browser_fetch_result = result;
    __asm__ volatile("" : : : "memory");
    browser_fetch_done = 1u;
}

static void browser_start_fetch(const char *url)
{
    strncpy(browser_fetch_url, url, sizeof(browser_fetch_url) - 1u);
    browser_fetch_url[sizeof(browser_fetch_url) - 1u] = '\0';
    browser_fetch_size = 0u;
    browser_fetch_result = 0;
    browser_fetch_done = 0u;
    browser_fetch_busy = 1u;
    if (!task_create(browser_fetch_task, 0)) {
        browser_fetch_busy = 0u;
        browser_fetch_done = 0u;
        strcpy(browser_status, "Could not create browser network task");
        browser_invalidate();
        return;
    }
    strcpy(browser_status, "Request running in background...");
    browser_invalidate();
}

static void browser_load_url(const char *url, int add_history)
{
    char requested[BROWSER_URL_CAP];
    if (!url || !url[0]) return;
    if (browser_fetch_busy) {
        strcpy(browser_status, "A network request is already in progress");
        browser_invalidate();
        return;
    }
    if (browser_normalize_url(url, requested, sizeof(requested)) != 0) {
        strcpy(browser_status, "Invalid or too-long URL");
        browser_invalidate();
        return;
    }

    if (add_history) browser_history_push(requested);
    strncpy(browser_url, requested, sizeof(browser_url) - 1u);
    browser_url[sizeof(browser_url) - 1u] = '\0';
    browser_redirect_count = 0u;
    browser_text_length = 0u;
    browser_text[0] = '\0';
    browser_scroll = 0u;
    browser_start_fetch(requested);
}

static void browser_finish_fetch(void)
{
    char requested[BROWSER_URL_CAP];
    char headers[4096];
    char location[BROWSER_URL_CAP];
    char *body;
    uint32_t size;
    int result;

    if (!browser_fetch_done) return;
    __asm__ volatile("" : : : "memory");
    browser_fetch_done = 0u;
    browser_fetch_busy = 0u;
    result = browser_fetch_result;
    size = browser_fetch_size;
    strncpy(requested, browser_fetch_url, sizeof(requested) - 1u);
    requested[sizeof(requested) - 1u] = '\0';

    if (result != 0) {
        switch (result) {
            case -1: strcpy(browser_status, "Invalid HTTP URL"); break;
            case -2: strcpy(browser_status, "Unsupported URL scheme"); break;
            case -3: strcpy(browser_status, "Network is not configured; waiting for DHCP"); break;
            case -4: strcpy(browser_status, "DNS lookup failed"); break;
            case -5: strcpy(browser_status, "ARP failed: gateway/host MAC not resolved"); break;
            case -6: strcpy(browser_status, "TCP connect timed out or was refused"); break;
            case -7: strcpy(browser_status, "HTTP request is too large"); break;
            case -8: strcpy(browser_status, "TCP connected, but no HTTP response arrived"); break;
            case -9: snprintf(browser_status, sizeof(browser_status),
                              "RTL8139 unavailable (init error %d)", rtl8139_last_error()); break;
            case -10:
                if (strncmp(requested, "https://", 8u) == 0)
                    snprintf(browser_status, sizeof(browser_status), "HTTPS/TLS: %s", ips_tls_last_error());
                else
                    strcpy(browser_status, "Network service task is not running");
                break;
            case -11: strcpy(browser_status, "HTTPS/TLS request write failed"); break;
            case -12: strcpy(browser_status, "HTTPS/TLS response read failed"); break;
            case -13: strcpy(browser_status, "HTTPS response exceeds the buffer limit"); break;
            case -14: strcpy(browser_status, "HTTPS server returned an empty response"); break;
            default: snprintf(browser_status, sizeof(browser_status),
                              "HTTP transport error %d", result); break;
        }
        browser_text_length = 0u;
        browser_text[0] = '\0';
        browser_invalidate();
        return;
    }

    browser_find_http_body(browser_response, &body);
    strncpy(headers, browser_response, sizeof(headers) - 1u);
    headers[sizeof(headers) - 1u] = '\0';

    if (headers[0] == 'H' && headers[1] == 'T' && headers[2] == 'T' &&
        headers[3] == 'P' && headers[4] == '/') {
        int status_code = 0;
        const char *space = strchr(headers, ' ');
        if (space && space[1] >= '0' && space[1] <= '9' &&
            space[2] >= '0' && space[2] <= '9' &&
            space[3] >= '0' && space[3] <= '9')
            status_code = (space[1] - '0') * 100 + (space[2] - '0') * 10 + (space[3] - '0');
        if (status_code == 301 || status_code == 302 || status_code == 303 ||
            status_code == 307 || status_code == 308) {
            if (browser_header_value(headers, "Location", location, sizeof(location)) == 0) {
                if (browser_redirect_count < 3u &&
                    (strncmp(location, "http://", 7u) == 0 ||
                     strncmp(location, "https://", 8u) == 0)) {
                    ++browser_redirect_count;
                    strncpy(browser_url, location, sizeof(browser_url) - 1u);
                    browser_url[sizeof(browser_url) - 1u] = '\0';
                    browser_start_fetch(location);
                    return;
                }
                strcpy(browser_status, "Redirect target unsupported or redirect limit reached");
                browser_text_length = 0u;
                browser_text[0] = '\0';
                browser_invalidate();
                return;
            }
        }
        snprintf(browser_status, sizeof(browser_status), "HTTP %d - %u bytes",
                 status_code, (unsigned)size);
    } else {
        snprintf(browser_status, sizeof(browser_status), "Received %u bytes", (unsigned)size);
    }
    browser_parse_html(body);
    if (!browser_text_length)
        strcpy(browser_status, "Page loaded, but no readable text was found");
    strncpy(browser_url, requested, sizeof(browser_url) - 1u);
    browser_url[sizeof(browser_url) - 1u] = '\0';
    if (browser_window)
        wm_set_title(browser_window, "IPSOS Browser");
    browser_scroll = 0u;
    browser_invalidate();
}

static void browser_render(Window_t *window)
{
    int x, y, w, h;
    int columns, visible_rows;
    uint32_t offset = 0;
    uint32_t visual_row = 0;
    char address_display[BROWSER_URL_CAP + 8];

    if (!window) return;
    x = window->x + 1;
    y = window->y + 22;
    w = window->w - 2;
    h = window->h - 23;
    if (w <= 0 || h <= 0) return;

    gfx_draw_rect(x, y, w, h, BROWSER_BG);
    gfx_draw_rect(x, y, w, BROWSER_TOOLBAR_H, BROWSER_TOOLBAR);
    gfx_draw_rect(x + 5, y + 5, 23, 20, BROWSER_STATUS_BG);
    gfx_draw_rect(x + 30, y + 5, 23, 20, BROWSER_STATUS_BG);
    gfx_draw_rect(x + 55, y + 5, 23, 20, BROWSER_STATUS_BG);
    gfx_draw_text(x + 12, y + 7, "<", BROWSER_TEXT);
    gfx_draw_text(x + 37, y + 7, ">", BROWSER_TEXT);
    gfx_draw_text(x + 62, y + 7, "R", BROWSER_TEXT);
    gfx_draw_rect(x + 84, y + 5, w - 90, 20, BROWSER_ADDRESS_BG);
    if (browser_address_editing) {
        uint32_t length = (uint32_t)strlen(browser_url);
        uint32_t cursor = browser_address_cursor > length ? length : browser_address_cursor;
        uint32_t out = 0;
        for (uint32_t i = 0; i <= length && out + 1u < sizeof(address_display); ++i) {
            if (i == cursor) address_display[out++] = '_';
            if (i < length && out + 1u < sizeof(address_display))
                address_display[out++] = browser_url[i];
        }
        address_display[out] = '\0';
    } else {
        strncpy(address_display, browser_url, sizeof(address_display) - 1u);
        address_display[sizeof(address_display) - 1u] = '\0';
    }
    gfx_draw_text(x + 90, y + 7, address_display, browser_address_editing ? BROWSER_LINK : BROWSER_TEXT);

    gfx_draw_rect(x, y + BROWSER_TOOLBAR_H, w, BROWSER_STATUS_H, BROWSER_STATUS_BG);
    gfx_draw_text(x + 8, y + BROWSER_TOOLBAR_H + 2, browser_status, BROWSER_MUTED);

    gfx_draw_rect(x, y + BROWSER_TOOLBAR_H + BROWSER_STATUS_H, w,
                  h - BROWSER_TOOLBAR_H - BROWSER_STATUS_H, BROWSER_BG);
    columns = (w - 20) / 8;
    if (columns < 1) columns = 1;
    if (columns > 150) columns = 150;
    visible_rows = (h - BROWSER_PAGE_TOP - 8) / BROWSER_LINE_H;
    if (visible_rows < 1) visible_rows = 1;

    while (offset < browser_text_length && visual_row < browser_scroll + (uint32_t)visible_rows) {
        char line[160];
        uint32_t line_offsets[160];
        int line_length = 0;
        while (offset < browser_text_length && line_length < columns) {
            char c = browser_text[offset];
            if (c == '\n') { ++offset; break; }
            line[line_length] = c;
            line_offsets[line_length] = offset;
            ++line_length;
            ++offset;
        }
        line[line_length] = '\0';
        if (visual_row >= browser_scroll) {
            int draw_y = y + BROWSER_PAGE_TOP + (int)(visual_row - browser_scroll) * BROWSER_LINE_H;
            for (int i = 0; i < line_length; ++i) {
                uint32_t color = BROWSER_TEXT;
                for (uint32_t link = 0; link < browser_link_count; ++link) {
                    if (line_offsets[i] >= browser_links[link].start &&
                        line_offsets[i] < browser_links[link].end) {
                        color = BROWSER_LINK;
                        break;
                    }
                }
                gfx_draw_char(x + 8 + i * 8, draw_y, line[i], color);
            }
        }
        ++visual_row;
        if (!line_length && offset >= browser_text_length) break;
    }

    if (!browser_text_length) {
        gfx_draw_text(x + 12, y + BROWSER_PAGE_TOP, "IPSOS Browser", BROWSER_ACCENT);
        gfx_draw_text(x + 12, y + BROWSER_PAGE_TOP + 24,
                      "Enter an http:// or https:// address above and press Enter.", BROWSER_TEXT);
        gfx_draw_text(x + 12, y + BROWSER_PAGE_TOP + 48,
                      "This first version renders readable HTML text only.", BROWSER_MUTED);
        gfx_draw_text(x + 12, y + BROWSER_PAGE_TOP + 72,
                      "HTTP/HTTPS via TLS 1.2/1.3; advanced CSS and JavaScript are limited.", BROWSER_MUTED);
    }
}

static int browser_offset_at(uint32_t target_row, uint32_t target_col, int columns,
                             uint32_t *result)
{
    uint32_t offset = 0;
    uint32_t row = 0;
    uint32_t col = 0;
    while (offset < browser_text_length) {
        char c = browser_text[offset];
        if (row == target_row && col == target_col) {
            *result = offset;
            return 0;
        }
        ++offset;
        if (c == '\n') { ++row; col = 0; }
        else if (++col >= (uint32_t)columns) { ++row; col = 0; }
    }
    return -1;
}

static void browser_navigate_link(const char *link)
{
    char target[BROWSER_URL_CAP];
    const char *scheme;
    uint32_t host_length = 0;
    if (!link || !*link) return;
    if (strncmp(link, "http://", 7u) == 0 || strncmp(link, "https://", 8u) == 0) {
        browser_load_url(link, 1);
        return;
    }
    if (strncmp(browser_url, "http://", 7u) != 0) {
        strcpy(browser_status, "Relative links from this URL are not supported");
        browser_invalidate();
        return;
    }
    scheme = browser_url + 7u;
    while (scheme[host_length] && scheme[host_length] != '/' && scheme[host_length] != '?')
        ++host_length;
    if (host_length + strlen(link) + 10u >= sizeof(target)) return;
    memcpy(target, "http://", 7u);
    memcpy(target + 7u, scheme, host_length);
    target[7u + host_length] = '\0';
    if (link[0] == '/') strcat(target, link);
    else if (link[0] == '#') return;
    else {
        const char *last = strrchr(browser_url, '/');
        if (last && last >= browser_url + 7u) {
            uint32_t prefix = (uint32_t)(last - browser_url + 1);
            if (prefix + strlen(link) + 1u >= sizeof(target)) return;
            memcpy(target, browser_url, prefix);
            target[prefix] = '\0';
            strcat(target, link);
        } else {
            strcat(target, "/");
            strcat(target, link);
        }
    }
    browser_load_url(target, 1);
}

static void browser_begin_address_edit(void)
{
    browser_address_editing = 1u;
    browser_address_replace = 1u;
    browser_address_cursor = (uint32_t)strlen(browser_url);
}

static void browser_key_event(Window_t *window, int key)
{
    uint32_t length;
    if (!window || window != browser_window || window->closed) return;

    if (browser_address_editing) {
        length = (uint32_t)strlen(browser_url);
        if (key == KEY_ESC) {
            browser_address_editing = 0u;
            browser_address_replace = 0u;
        } else if (key == KEY_ENTER || key == '\n') {
            browser_address_editing = 0u;
            browser_address_replace = 0u;
            browser_load_url(browser_url, 1);
            return;
        } else if (key == KEY_LEFT) {
            if (browser_address_cursor) --browser_address_cursor;
            browser_address_replace = 0u;
        } else if (key == KEY_RIGHT) {
            if (browser_address_cursor < length) ++browser_address_cursor;
            browser_address_replace = 0u;
        } else if (key == KEY_HOME) {
            browser_address_cursor = 0u;
            browser_address_replace = 0u;
        } else if (key == KEY_END) {
            browser_address_cursor = length;
            browser_address_replace = 0u;
        } else if (key == KEY_BACKSPACE || key == '\b') {
            if (browser_address_replace) {
                browser_url[0] = '\0';
                browser_address_cursor = 0u;
                browser_address_replace = 0u;
            } else if (browser_address_cursor && length) {
                for (uint32_t i = browser_address_cursor - 1u; i < length; ++i)
                    browser_url[i] = browser_url[i + 1u];
                --browser_address_cursor;
            }
        } else if (key == KEY_DELETE) {
            if (browser_address_replace) {
                browser_url[0] = '\0';
                browser_address_cursor = 0u;
                browser_address_replace = 0u;
            } else if (browser_address_cursor < length) {
                for (uint32_t i = browser_address_cursor; i < length; ++i)
                    browser_url[i] = browser_url[i + 1u];
            }
        } else if (key >= 32 && key <= 126) {
            if (browser_address_replace) {
                browser_url[0] = '\0';
                browser_address_cursor = 0u;
                length = 0u;
                browser_address_replace = 0u;
            }
            if (length + 1u < sizeof(browser_url)) {
                for (uint32_t i = length + 1u; i > browser_address_cursor; --i)
                    browser_url[i] = browser_url[i - 1u];
                browser_url[browser_address_cursor++] = (char)key;
            }
        }
        browser_invalidate();
        return;
    }

    if (key == KEY_F6 || key == '/') {
        browser_begin_address_edit();
    } else if (key == KEY_ENTER || key == '\n') {
        browser_load_url(browser_url, 1);
        return;
    } else if (key == KEY_ESC) {
        browser_begin_address_edit();
    } else if (key == KEY_BACKSPACE || key == '\b' || key == KEY_LEFT) {
        if (browser_history_index > 0) {
            --browser_history_index;
            browser_load_url(browser_history[browser_history_index], 0);
            return;
        }
    } else if (key == 'r' || key == 'R') {
        browser_load_url(browser_url, 0);
        return;
    } else if (key == KEY_UP) {
        if (browser_scroll) --browser_scroll;
    } else if (key == KEY_DOWN) {
        ++browser_scroll;
    } else if (key == KEY_PAGE_UP) {
        browser_scroll = browser_scroll > 10u ? browser_scroll - 10u : 0u;
    } else if (key == KEY_PAGE_DOWN) {
        browser_scroll += 10u;
    } else if (key == KEY_RIGHT && browser_history_index + 1 < (int32_t)browser_history_count) {
        ++browser_history_index;
        browser_load_url(browser_history[browser_history_index], 0);
        return;
    }
    browser_invalidate();
}

static void browser_mouse_event(Window_t *window, int client_x, int client_y, int buttons)
{
    int w, h, columns;
    (void)buttons;
    if (!window || window != browser_window || window->closed) return;
    w = window->w - 2;
    h = window->h - 23;
    if (client_y >= 0 && client_y < BROWSER_TOOLBAR_H) {
        if (client_x < 30) {
            if (browser_history_index > 0) {
                --browser_history_index;
                browser_load_url(browser_history[browser_history_index], 0);
            }
        } else if (client_x < 55) {
            if (browser_history_index + 1 < (int32_t)browser_history_count) {
                ++browser_history_index;
                browser_load_url(browser_history[browser_history_index], 0);
            }
        } else if (client_x < 80) {
            browser_load_url(browser_url, 0);
        } else {
            browser_begin_address_edit();
            browser_invalidate();
        }
        return;
    }
    if (client_y >= BROWSER_PAGE_TOP && client_y < h) {
        columns = (w - 20) / 8;
        if (columns < 1) columns = 1;
        if (columns > 150) columns = 150;
        {
            uint32_t offset;
            uint32_t row = browser_scroll + (uint32_t)((client_y - BROWSER_PAGE_TOP) / BROWSER_LINE_H);
            uint32_t col = client_x >= 8 ? (uint32_t)((client_x - 8) / 8) : 0u;
            if (browser_offset_at(row, col, columns, &offset) == 0) {
                for (uint32_t i = 0; i < browser_link_count; ++i) {
                    if (offset >= browser_links[i].start && offset < browser_links[i].end) {
                        browser_navigate_link(browser_links[i].url);
                        return;
                    }
                }
            }
        }
    }
}

void browser_open(void)
{
    int sw, sh, width, height;
    if (browser_window && !browser_window->closed) {
        wm_focus(browser_window);
        return;
    }
    sw = (int)gfx_width();
    sh = (int)gfx_height();
    width = sw > 1000 ? 900 : sw - 30;
    height = sh > 700 ? 620 : sh - 50;
    if (width < 300) width = sw;
    if (height < 220) height = sh;
    browser_window = wm_create((sw - width) / 2, (sh - height) / 2,
                               width, height, "IPSOS Browser", 1);
    if (!browser_window) return;
    wm_set_renderer(browser_window, browser_render);
    wm_set_input_handlers(browser_window, browser_key_event, browser_mouse_event);
    browser_address_editing = 0u;
    browser_address_replace = 0u;
    browser_address_cursor = (uint32_t)strlen(browser_url);
    browser_text_length = 0u;
    browser_text[0] = '\0';
    browser_link_count = 0u;
    browser_scroll = 0u;
    strcpy(browser_status, "Ready - click the address bar, type an http:// URL, press Enter");
    browser_invalidate();
}

void browser_poll(void)
{
    browser_finish_fetch();
    if (browser_window && browser_window->closed) {
        wm_destroy(browser_window);
        browser_window = 0;
    }
}
