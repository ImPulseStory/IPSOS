#include "browser_engine.h"
#include "browser_js.h"
#include "../../include/window.h"
#include "../../include/gfx.h"
#include "../../include/keyboard.h"
#include "../../api/api.h"
#include "../../include/task.h"
#include "../../include/net.h"
#include "../net/http_client.h"
#include "../net/tls_client.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#define BROWSER_URL_CAP       256u
#define BROWSER_HTML_CAP      32768u
#define BROWSER_RESPONSE_CAP  32768u
#define BROWSER_CSS_CAP       8192u
#define BROWSER_HISTORY_CAP   12u
#define BROWSER_STYLESHEETS   8u
#define BROWSER_TOOLBAR_H     44
#define BROWSER_PAGE_TOP      54
#define BROWSER_STATUS_H      22
#define BROWSER_CELL_W        8
#define BROWSER_CELL_H        16
#define BROWSER_MARGIN_X      12
#define BROWSER_TEXT_COLOR    GFX_RGB(31, 41, 55)
#define BROWSER_PAGE_BG       GFX_RGB(250, 251, 253)
#define BROWSER_TOOLBAR_BG    GFX_RGB(28, 37, 50)
#define BROWSER_BUTTON_BG     GFX_RGB(43, 56, 73)
#define BROWSER_ADDRESS_BG    GFX_RGB(15, 23, 34)
#define BROWSER_STATUS_BG     GFX_RGB(25, 34, 46)
#define BROWSER_ACCENT        GFX_RGB(90, 174, 245)
#define BROWSER_MUTED         GFX_RGB(166, 181, 199)
#define BROWSER_ERROR         GFX_RGB(255, 139, 128)

static window_t browser_window;
static BrowserDocument browser_documents[2];
static volatile uint32_t browser_active_document;
static volatile uint8_t browser_fetch_busy;
static volatile uint8_t browser_fetch_done;
static volatile int browser_fetch_result;
static volatile uint32_t browser_fetch_target;
static char browser_fetch_url[BROWSER_URL_CAP];
static char browser_final_url[BROWSER_URL_CAP];
static char browser_fetch_base_url[BROWSER_URL_CAP];
static char browser_fetch_title[BROWSER_JS_TITLE_CAP];
static char browser_status[160] = "Ready";
static char browser_url[BROWSER_URL_CAP] = "http://neverssl.com/";
static char browser_base_url[BROWSER_URL_CAP] = "http://neverssl.com/";
static char browser_address[BROWSER_URL_CAP] = "http://neverssl.com/";
static uint8_t browser_address_editing;
static uint8_t browser_address_replace;
static uint32_t browser_address_cursor;
static uint32_t browser_scroll;
static char browser_history[BROWSER_HISTORY_CAP][BROWSER_URL_CAP];
static uint32_t browser_history_count;
static int32_t browser_history_index = -1;

/* The network task owns these buffers while a navigation is in flight. */
static char browser_response_buffer[BROWSER_RESPONSE_CAP];
static char browser_raw_html[BROWSER_HTML_CAP];
static char browser_processed_html[BROWSER_HTML_CAP];
static char browser_external_css[BROWSER_CSS_CAP];
static BrowserJsExternalScript browser_external_scripts[BROWSER_JS_EXTERNAL_LIMIT];
static uint32_t browser_external_script_count;

static BrowserDocument *browser_document(void)
{
    return &browser_documents[browser_active_document & 1u];
}

static void browser_set_status(const char *status)
{
    if (!status) status = "";
    strncpy(browser_status, status, sizeof(browser_status) - 1u);
    browser_status[sizeof(browser_status) - 1u] = '\0';
    if (browser_window) window_invalidate(browser_window);
}

static int browser_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char browser_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static int browser_equal_ci_n(const char *a, const char *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i)
        if (browser_lower(a[i]) != browser_lower(b[i])) return 0;
    return 1;
}


static int browser_normalize_url(const char *input, char *out, uint32_t capacity)
{
    const char *start = input;
    const char *end;
    uint32_t length;
    if (!input || !out || capacity < 9u) return -1;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') ++start;
    end = start + strlen(start);
    while (end > start && browser_is_space(end[-1])) --end;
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

static int browser_resolve_url(const char *base, const char *reference,
                               char *out, uint32_t capacity)
{
    const char *authority_end;
    const char *path_start;
    const char *last_slash;
    uint32_t used = 0;
    if (!base || !reference || !out || capacity < 10u) return -1;
    while (*reference == ' ' || *reference == '\t' || *reference == '\r' || *reference == '\n') ++reference;
    if (!*reference) return -1;
    if (strncmp(reference, "http://", 7u) == 0 || strncmp(reference, "https://", 8u) == 0) {
        if (strlen(reference) + 1u > capacity) return -1;
        strcpy(out, reference);
        return 0;
    }
    if (reference[0] == '/' && reference[1] == '/') {
        if (strncmp(base, "https://", 8u) == 0) {
            if (strlen(reference) + 9u > capacity) return -1;
            strcpy(out, "https:"); strcat(out, reference);
        } else {
            if (strlen(reference) + 8u > capacity) return -1;
            strcpy(out, "http:"); strcat(out, reference);
        }
        return 0;
    }

    path_start = strstr(base, "://");
    if (!path_start) return browser_normalize_url(reference, out, capacity);
    authority_end = strchr(path_start + 3, '/');
    if (reference[0] == '/') {
        used = (uint32_t)((authority_end ? authority_end : base + strlen(base)) - base);
        if (used + strlen(reference) + 1u > capacity) return -1;
        memcpy(out, base, used);
        strcpy(out + used, reference);
        return 0;
    }

    if (!authority_end) {
        used = (uint32_t)strlen(base);
        if (used + 2u + strlen(reference) > capacity) return -1;
        memcpy(out, base, used);
        if (used == 0 || out[used - 1u] != '/') out[used++] = '/';
        strcpy(out + used, reference);
        return 0;
    }
    last_slash = strrchr(authority_end, '/');
    if (!last_slash) last_slash = authority_end;
    used = (uint32_t)(last_slash - base + 1);
    if (used + strlen(reference) + 1u > capacity) return -1;
    memcpy(out, base, used);
    strcpy(out + used, reference);
    return 0;
}

static int browser_parse_http_response(char *response, char **body, int *status_code,
                                 char *location, uint32_t location_capacity)
{
    char *separator;
    const char *space;
    if (!response || !body) return -1;
    if (location && location_capacity) location[0] = '\0';
    separator = strstr(response, "\r\n\r\n");
    if (!separator) { *body = response; if (status_code) *status_code = 0; return 0; }
    *separator = '\0';
    *body = separator + 4;
    if (status_code) {
        *status_code = 0;
        if (strncmp(response, "HTTP/", 5u) == 0 && (space = strchr(response, ' ')) != 0 &&
            space[1] >= '0' && space[1] <= '9' && space[2] >= '0' && space[2] <= '9' &&
            space[3] >= '0' && space[3] <= '9')
            *status_code = (space[1] - '0') * 100 + (space[2] - '0') * 10 + (space[3] - '0');
    }
    if (location && location_capacity) {
        const char *line = strstr(response, "\r\n");
        if (line) line += 2;
        while (line && *line) {
            const char *end = strstr(line, "\r\n");
            uint32_t length = end ? (uint32_t)(end - line) : (uint32_t)strlen(line);
            if (length > 9u && browser_equal_ci_n(line, "Location:", 9u)) {
                uint32_t start = 9u, n = 0;
                while (start < length && (line[start] == ' ' || line[start] == '\t')) ++start;
                while (start < length && n + 1u < location_capacity) location[n++] = line[start++];
                location[n] = '\0';
                break;
            }
            line = end ? end + 2 : 0;
        }
    }
    return 0;
}

static void browser_history_push(const char *url)
{
    if (browser_history_index >= 0 &&
        strcmp(browser_history[browser_history_index], url) == 0) return;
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
    browser_history_index = (int32_t)browser_history_count++;
}

static int browser_append_css(const char *text)
{
    uint32_t used = (uint32_t)strlen(browser_external_css);
    uint32_t length = (uint32_t)strlen(text);
    if (used + length + 2u > sizeof(browser_external_css)) return -1;
    memcpy(browser_external_css + used, text, length);
    used += length;
    browser_external_css[used++] = '\n';
    browser_external_css[used] = '\0';
    return 0;
}

static int browser_fetch_css(const char *url)
{
    char *body;
    int status = 0;
    uint32_t size = 0;
    if (ips_http_get(url, browser_response_buffer, sizeof(browser_response_buffer), &size) != 0)
        return -1;
    browser_response_buffer[size < sizeof(browser_response_buffer) ? size : sizeof(browser_response_buffer) - 1u] = '\0';
    browser_parse_http_response(browser_response_buffer, &body, &status, 0, 0);
    if (status && (status < 200 || status >= 300)) return -1;
    return browser_append_css(body);
}

static void browser_fetch_external_script(const char *base_url, const char *reference)
{
    BrowserJsExternalScript *script;
    char absolute[BROWSER_URL_CAP];
    char *body;
    uint32_t size = 0;
    int status = 0;
    if (!base_url || !reference || !reference[0] ||
        browser_external_script_count >= BROWSER_JS_EXTERNAL_LIMIT ||
        browser_resolve_url(base_url, reference, absolute, sizeof(absolute)) != 0)
        return;
    if (ips_http_get(absolute, browser_response_buffer,
                     sizeof(browser_response_buffer), &size) != 0)
        return;
    if (size >= sizeof(browser_response_buffer)) size = sizeof(browser_response_buffer) - 1u;
    browser_response_buffer[size] = '\0';
    browser_parse_http_response(browser_response_buffer, &body, &status, 0, 0);
    if ((status && (status < 200 || status >= 300)) ||
        body < browser_response_buffer || body > browser_response_buffer + size)
        return;
    size = (uint32_t)(browser_response_buffer + size - body);
    script = &browser_external_scripts[browser_external_script_count];
    if (size >= sizeof(script->source)) return;
    strncpy(script->url, reference, sizeof(script->url) - 1u);
    script->url[sizeof(script->url) - 1u] = '\0';
    memcpy(script->source, body, size);
    script->source[size] = '\0';
    script->length = size;
    ++browser_external_script_count;
}

static int browser_fetch_page(const char *initial_url, uint32_t target_document)
{
    char current[BROWSER_URL_CAP];
    char location[BROWSER_URL_CAP];
    char base_url[BROWSER_URL_CAP];
    char style_urls[BROWSER_STYLESHEETS][BROWSER_ENGINE_URL_CAP];
    char resolved[BROWSER_URL_CAP];
    char js_title[BROWSER_JS_TITLE_CAP];
    char page_title[BROWSER_JS_TITLE_CAP];
    char *body;
    uint32_t size = 0, executed_script_count = 0;
    int status = 0;
    int request_result;

    strncpy(current, initial_url, sizeof(current) - 1u);
    current[sizeof(current) - 1u] = '\0';
    browser_external_css[0] = '\0';
    browser_external_script_count = 0u;

    for (uint32_t redirect = 0; redirect < 4u; ++redirect) {
        request_result = ips_http_get(current, browser_response_buffer,
                                      sizeof(browser_response_buffer), &size);
        if (request_result != 0) return request_result;
        if (size >= sizeof(browser_response_buffer)) size = sizeof(browser_response_buffer) - 1u;
        browser_response_buffer[size] = '\0';
        browser_parse_http_response(browser_response_buffer, &body, &status, location, sizeof(location));
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            if (!location[0] || browser_resolve_url(current, location, resolved, sizeof(resolved)) != 0)
                return -20;
            strncpy(current, resolved, sizeof(current) - 1u);
            current[sizeof(current) - 1u] = '\0';
            continue;
        }
        if (status && (status < 200 || status >= 300)) return -21;
        break;
    }
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
        return -22;

    if (body < browser_response_buffer || body > browser_response_buffer + size) return -23;
    {
        uint32_t body_size = (uint32_t)(browser_response_buffer + size - body);
        if (body_size >= sizeof(browser_raw_html)) body_size = sizeof(browser_raw_html) - 1u;
        memcpy(browser_raw_html, body, body_size);
        browser_raw_html[body_size] = '\0';
    }

    strncpy(base_url, current, sizeof(base_url) - 1u);
    base_url[sizeof(base_url) - 1u] = '\0';
    if (browser_engine_find_base_href(browser_raw_html, resolved, sizeof(resolved)) == 0) {
        char absolute[BROWSER_URL_CAP];
        if (browser_resolve_url(current, resolved, absolute, sizeof(absolute)) == 0) {
            strncpy(base_url, absolute, sizeof(base_url) - 1u);
            base_url[sizeof(base_url) - 1u] = '\0';
        }
    }

    {
        uint32_t style_count = browser_engine_collect_stylesheets(
            browser_raw_html, style_urls, BROWSER_STYLESHEETS);
        for (uint32_t i = 0; i < style_count; ++i) {
            if (browser_resolve_url(base_url, style_urls[i], resolved, sizeof(resolved)) == 0)
                (void)browser_fetch_css(resolved);
        }
    }

    {
        char script_urls[BROWSER_JS_EXTERNAL_LIMIT][BROWSER_ENGINE_URL_CAP];
        uint32_t script_count = browser_engine_collect_scripts(
            browser_raw_html, script_urls, BROWSER_JS_EXTERNAL_LIMIT);
        for (uint32_t i = 0; i < script_count; ++i)
            browser_fetch_external_script(base_url, script_urls[i]);
    }

    if (browser_js_process_html_with_external(
            browser_raw_html, browser_processed_html, sizeof(browser_processed_html),
            js_title, sizeof(js_title), &executed_script_count,
            browser_external_scripts, browser_external_script_count) != 0)
        return -24;

    if (browser_engine_extract_title(browser_processed_html, page_title, sizeof(page_title)) != 0)
        strncpy(page_title, "IPSOS Browser", sizeof(page_title));
    page_title[sizeof(page_title) - 1u] = '\0';
    if (js_title[0]) {
        strncpy(page_title, js_title, sizeof(page_title) - 1u);
        page_title[sizeof(page_title) - 1u] = '\0';
    }

    if (browser_engine_parse(&browser_documents[target_document & 1u],
                             browser_processed_html, browser_external_css,
                             BROWSER_TEXT_COLOR) != 0)
        return -25;

    strncpy(browser_final_url, current, sizeof(browser_final_url) - 1u);
    browser_final_url[sizeof(browser_final_url) - 1u] = '\0';
    strncpy(browser_fetch_base_url, base_url, sizeof(browser_fetch_base_url) - 1u);
    browser_fetch_base_url[sizeof(browser_fetch_base_url) - 1u] = '\0';
    strncpy(browser_fetch_title, page_title, sizeof(browser_fetch_title) - 1u);
    browser_fetch_title[sizeof(browser_fetch_title) - 1u] = '\0';
    return 0;
}

static void browser_fetch_task(void *arg)
{
    int result;
    (void)arg;
    result = browser_fetch_page(browser_fetch_url, browser_fetch_target);
    browser_fetch_result = result;
    __asm__ volatile("" : : : "memory");
    browser_fetch_done = 1u;
}

static void browser_start_fetch(const char *input, int add_history)
{
    char normalized[BROWSER_URL_CAP];
    if (!input || !input[0]) return;
    if (browser_fetch_busy) { browser_set_status("A request is already in progress"); return; }
    if (browser_normalize_url(input, normalized, sizeof(normalized)) != 0) {
        browser_set_status("Invalid or oversized URL");
        return;
    }
    if (add_history) browser_history_push(normalized);
    strncpy(browser_url, normalized, sizeof(browser_url) - 1u);
    browser_url[sizeof(browser_url) - 1u] = '\0';
    strncpy(browser_address, normalized, sizeof(browser_address) - 1u);
    browser_address[sizeof(browser_address) - 1u] = '\0';
    browser_address_cursor = (uint32_t)strlen(browser_address);
    browser_fetch_target = (browser_active_document ^ 1u) & 1u;
    strncpy(browser_fetch_url, normalized, sizeof(browser_fetch_url) - 1u);
    browser_fetch_url[sizeof(browser_fetch_url) - 1u] = '\0';
    browser_fetch_done = 0u;
    browser_fetch_busy = 1u;
    browser_scroll = 0u;
    browser_set_status("Loading page and stylesheets...");
    if (!task_create(browser_fetch_task, 0)) {
        browser_fetch_busy = 0u;
        browser_set_status("Could not create browser network task");
    }
}

static void browser_poll_fetch(void)
{
    int result;
    if (!browser_fetch_done) return;
    __asm__ volatile("" : : : "memory");
    browser_fetch_done = 0u;
    browser_fetch_busy = 0u;
    result = browser_fetch_result;
    if (result != 0) {
        switch (result) {
            case -1: strcpy(browser_status, "Invalid URL or HTTP transport rejected the URL"); break;
            case -2: strcpy(browser_status, "Unsupported URL scheme"); break;
            case -3: strcpy(browser_status, "Network is not configured; check DHCP and net"); break;
            case -4: strcpy(browser_status, "DNS lookup failed"); break;
            case -5: strcpy(browser_status, "ARP resolution failed"); break;
            case -6: strcpy(browser_status, "TCP connection timed out or was refused"); break;
            case -7: strcpy(browser_status, "HTTP request is too large"); break;
            case -8: strcpy(browser_status, "TCP connected, but no HTTP response arrived"); break;
            case -9: strcpy(browser_status, "RTL8139 is unavailable"); break;
            case -10:
                if (strncmp(browser_fetch_url, "https://", 8u) == 0)
                    snprintf(browser_status, sizeof(browser_status), "HTTPS/TLS: %s", ips_tls_last_error());
                else
                    strcpy(browser_status, "Network service is not running");
                break;
            case -11: strcpy(browser_status, "HTTPS/TLS request write failed"); break;
            case -12: strcpy(browser_status, "HTTPS/TLS response read failed"); break;
            case -13: strcpy(browser_status, "HTTPS response exceeds the buffer limit"); break;
            case -14: strcpy(browser_status, "HTTPS server returned an empty response"); break;
            case -20: strcpy(browser_status, "Redirect response has no valid Location"); break;
            case -21: strcpy(browser_status, "Server returned a non-success HTTP status"); break;
            case -22: strcpy(browser_status, "Too many HTTP redirects"); break;
            case -23: strcpy(browser_status, "Invalid HTTP response boundaries"); break;
            case -24: strcpy(browser_status, "Could not prepare page scripts"); break;
            case -25: strcpy(browser_status, "HTML/CSS engine rejected the document"); break;
            default: snprintf(browser_status, sizeof(browser_status), "HTTP engine error %d", result); break;
        }
        window_invalidate(browser_window);
        return;
    }
    browser_active_document = browser_fetch_target & 1u;
    strncpy(browser_url, browser_final_url, sizeof(browser_url) - 1u);
    browser_url[sizeof(browser_url) - 1u] = '\0';
    strncpy(browser_base_url, browser_fetch_base_url, sizeof(browser_base_url) - 1u);
    browser_base_url[sizeof(browser_base_url) - 1u] = '\0';
    if (browser_fetch_title[0]) window_set_title(browser_window, browser_fetch_title);
    snprintf(browser_status, sizeof(browser_status), "Loaded: %s", browser_fetch_title[0] ? browser_fetch_title : browser_final_url);
    window_invalidate(browser_window);
}

static uint32_t browser_line_end(const BrowserDocument *doc, uint32_t start, uint32_t columns)
{
    uint32_t end = start;
    uint32_t hard_end = start + columns;
    if (hard_end > doc->length) hard_end = doc->length;
    while (end < hard_end && doc->text[end] != '\n') ++end;
    if (end == hard_end && end < doc->length && doc->text[end] != '\n') {
        uint32_t split = end;
        while (split > start && doc->text[split - 1u] != ' ') --split;
        if (split > start) end = split - 1u;
    }
    return end;
}

static uint32_t browser_next_line(const BrowserDocument *doc, uint32_t end)
{
    uint32_t next = end;
    if (next < doc->length && doc->text[next] == '\n') ++next;
    else if (next < doc->length && doc->text[next] == ' ') ++next;
    return next;
}

static uint32_t browser_justify_extra(uint32_t space_index, uint32_t extra, uint32_t spaces);

static void browser_draw_document(window_t window, int width, int height)
{
    const BrowserDocument *doc = browser_document();
    uint32_t columns = width > BROWSER_MARGIN_X * 2 ?
        (uint32_t)(width - BROWSER_MARGIN_X * 2) / BROWSER_CELL_W : 1u;
    uint32_t visible_rows = height > BROWSER_PAGE_TOP + BROWSER_STATUS_H ?
        (uint32_t)(height - BROWSER_PAGE_TOP - BROWSER_STATUS_H) / BROWSER_CELL_H : 1u;
    uint32_t offset = 0, row = 0;
    if (!columns) columns = 1u;
    window_draw_rect(window, 0, BROWSER_TOOLBAR_H, width,
                     height - BROWSER_TOOLBAR_H - BROWSER_STATUS_H, BROWSER_PAGE_BG);
    while (offset < doc->length) {
        uint32_t end = browser_line_end(doc, offset, columns);
        uint32_t line_len = end - offset;
        uint8_t align = offset < doc->length ? doc->alignments[offset] : 0u;
        uint32_t col_start = 0;
        uint32_t justify_spaces = 0, justify_extra = 0, justify_space_index = 0, draw_col = 0;
        int justify_line = align == 3u && end < doc->length && doc->text[end] == ' ';
        int y = row >= browser_scroll ?
            BROWSER_PAGE_TOP + (int)(row - browser_scroll) * BROWSER_CELL_H : BROWSER_PAGE_TOP;
        if (align == 1u && line_len < columns) col_start = (columns - line_len) / 2u;
        else if (align == 2u && line_len < columns) col_start = columns - line_len;
        if (justify_line) {
            for (uint32_t i = offset; i < end; ++i) if (doc->text[i] == ' ') ++justify_spaces;
            if (justify_spaces) justify_extra = columns > line_len ? columns - line_len : 0u;
            else justify_line = 0;
        }
        if (row >= browser_scroll && row < browser_scroll + visible_rows) {
            for (uint32_t i = offset; i < end; ++i) {
                uint32_t bg = doc->backgrounds[i] == BROWSER_BG_TRANSPARENT ?
                    BROWSER_PAGE_BG : doc->backgrounds[i];
                uint32_t fg = doc->colors[i] ? doc->colors[i] : BROWSER_TEXT_COLOR;
                uint32_t column = justify_line ? draw_col : col_start + i - offset;
                int x = BROWSER_MARGIN_X + (int)column * BROWSER_CELL_W;
                window_draw_char(window, x, y, doc->text[i], fg, bg);
                if (doc->flags[i] & BROWSER_TEXT_UNDERLINE)
                    window_draw_line(window, x, y + 14, x + 7, y + 14, fg);
                if (doc->flags[i] & BROWSER_TEXT_STRIKE)
                    window_draw_line(window, x, y + 8, x + 7, y + 8, fg);
                if (justify_line) {
                    ++draw_col;
                    if (doc->text[i] == ' ')
                        draw_col += browser_justify_extra(justify_space_index++,
                                                          justify_extra, justify_spaces);
                }
            }
        }
        offset = browser_next_line(doc, end);
        ++row;
    }
    if (doc->length == 0u) {
        window_draw_text(window, BROWSER_MARGIN_X, BROWSER_PAGE_TOP,
                         "Enter an http:// address above", BROWSER_TEXT_COLOR);
    }
}

static void browser_render(window_t window, int width, int height)
{
    char address_display[BROWSER_URL_CAP + 8u];
    int address_width;
    window_draw_clear(window, BROWSER_PAGE_BG);
    window_draw_rect(window, 0, 0, width, BROWSER_TOOLBAR_H, BROWSER_TOOLBAR_BG);
    window_draw_rect(window, 7, 8, 28, 27, BROWSER_BUTTON_BG);
    window_draw_rect(window, 39, 8, 28, 27, BROWSER_BUTTON_BG);
    window_draw_rect(window, 71, 8, 28, 27, BROWSER_BUTTON_BG);
    window_draw_text(window, 16, 14, "<", 0xFFFFFFFFu);
    window_draw_text(window, 48, 14, ">", 0xFFFFFFFFu);
    window_draw_text(window, 78, 14, "R", 0xFFFFFFFFu);
    address_width = width - 112;
    if (address_width < 40) address_width = 40;
    window_draw_rect(window, 105, 8, address_width, 27, BROWSER_ADDRESS_BG);
    if (browser_address_editing) {
        uint32_t n = (uint32_t)strlen(browser_address);
        uint32_t cursor = browser_address_cursor < n ? browser_address_cursor : n;
        uint32_t take = n;
        if (take + 2u >= sizeof(address_display)) take = sizeof(address_display) - 3u;
        memcpy(address_display, browser_address, take);
        address_display[take] = '\0';
        if (cursor < take) {
            for (uint32_t i = take + 1u; i > cursor; --i) address_display[i] = address_display[i - 1u];
            address_display[cursor] = '|';
        } else {
            address_display[take] = '|';
            address_display[take + 1u] = '\0';
        }
    } else {
        strncpy(address_display, browser_address, sizeof(address_display) - 1u);
        address_display[sizeof(address_display) - 1u] = '\0';
    }
    window_draw_text(window, 112, 14, address_display, 0xFFE7EEF7u);
    browser_draw_document(window, width, height);
    window_draw_rect(window, 0, height - BROWSER_STATUS_H, width, BROWSER_STATUS_H, BROWSER_STATUS_BG);
    window_draw_text(window, 9, height - 17, browser_status,
                     browser_fetch_busy ? BROWSER_MUTED :
                     (strstr(browser_status, "failed") || strstr(browser_status, "error") ? BROWSER_ERROR : 0xFFD4DEE9u));
}

static uint32_t browser_justify_extra(uint32_t space_index, uint32_t extra, uint32_t spaces)
{
    if (!spaces) return 0u;
    return extra / spaces + (space_index < extra % spaces ? 1u : 0u);
}

static uint32_t browser_offset_at(uint32_t wanted_row, uint32_t wanted_col, uint32_t columns)
{
    const BrowserDocument *doc = browser_document();
    uint32_t offset = 0, row = 0;
    while (offset < doc->length) {
        uint32_t end = browser_line_end(doc, offset, columns);
        if (row == wanted_row) {
            if (offset < end && doc->alignments[offset] == 3u &&
                end < doc->length && doc->text[end] == ' ') {
                uint32_t spaces = 0, space_index = 0, x = 0;
                uint32_t line_len = end - offset;
                uint32_t extra = columns > line_len ? columns - line_len : 0u;
                for (uint32_t i = offset; i < end; ++i) if (doc->text[i] == ' ') ++spaces;
                if (spaces) {
                    for (uint32_t i = offset; i < end; ++i) {
                        if (wanted_col < x + 1u) return i;
                        ++x;
                        if (doc->text[i] == ' ') {
                            uint32_t gap = browser_justify_extra(space_index++, extra, spaces);
                            if (wanted_col < x + gap) return i;
                            x += gap;
                        }
                    }
                    return end;
                }
            }
            {
                uint32_t index = offset + wanted_col;
                if (index > end) index = end;
                return index;
            }
        }
        offset = browser_next_line(doc, end);
        ++row;
    }
    return doc->length;
}

static void browser_navigate_link(const char *href)
{
    char resolved[BROWSER_URL_CAP];
    if (browser_resolve_url(browser_base_url, href, resolved, sizeof(resolved)) == 0)
        browser_start_fetch(resolved, 1);
    else browser_set_status("Unsupported or oversized link URL");
}

static void browser_begin_address_edit(void)
{
    browser_address_editing = 1u;
    browser_address_replace = 1u;
    browser_address_cursor = 0u;
    window_invalidate(browser_window);
}

static void browser_key(window_t window, int key)
{
    uint32_t length;
    (void)window;
    if (browser_address_editing) {
        length = (uint32_t)strlen(browser_address);
        if (key == KEY_ESC) {
            browser_address_editing = 0u;
            browser_address_replace = 0u;
            strncpy(browser_address, browser_url, sizeof(browser_address) - 1u);
            browser_address[sizeof(browser_address) - 1u] = '\0';
        } else if (key == '\n') {
            browser_address_editing = 0u;
            browser_address_replace = 0u;
            browser_start_fetch(browser_address, 1);
        } else if (key == KEY_LEFT) {
            if (browser_address_cursor) --browser_address_cursor;
        } else if (key == KEY_RIGHT) {
            if (browser_address_cursor < length) ++browser_address_cursor;
        } else if (key == KEY_HOME) browser_address_cursor = 0u;
        else if (key == KEY_END) browser_address_cursor = length;
        else if (key == KEY_BACKSPACE || key == '\b') {
            if (browser_address_replace) {
                browser_address[0] = '\0'; browser_address_cursor = 0u; browser_address_replace = 0u;
            } else if (browser_address_cursor) {
                for (uint32_t i = browser_address_cursor; i < length; ++i)
                    browser_address[i - 1u] = browser_address[i];
                browser_address[--browser_address_cursor] = '\0';
            }
        } else if (key == KEY_DELETE) {
            if (browser_address_replace) {
                browser_address[0] = '\0'; browser_address_cursor = 0u; browser_address_replace = 0u;
            } else if (browser_address_cursor < length) {
                for (uint32_t i = browser_address_cursor; i < length; ++i)
                    browser_address[i] = browser_address[i + 1u];
            }
        } else if (key >= 32 && key <= 126 && length + 1u < sizeof(browser_address)) {
            if (browser_address_replace) {
                browser_address[0] = '\0'; length = 0u; browser_address_cursor = 0u;
                browser_address_replace = 0u;
            }
            for (uint32_t i = length + 1u; i > browser_address_cursor; --i)
                browser_address[i] = browser_address[i - 1u];
            browser_address[browser_address_cursor++] = (char)key;
        }
        window_invalidate(browser_window);
        return;
    }
    if (key == '\n' || key == KEY_F6) browser_begin_address_edit();
    else if (key == KEY_F5) browser_start_fetch(browser_url, 0);
    else if (key == KEY_UP) { if (browser_scroll) --browser_scroll; window_invalidate(browser_window); }
    else if (key == KEY_DOWN) { ++browser_scroll; window_invalidate(browser_window); }
    else if (key == KEY_PAGE_UP) { browser_scroll = browser_scroll > 12u ? browser_scroll - 12u : 0u; window_invalidate(browser_window); }
    else if (key == KEY_PAGE_DOWN) { browser_scroll += 12u; window_invalidate(browser_window); }
    else if (key == KEY_HOME) { browser_scroll = 0u; window_invalidate(browser_window); }
}

static void browser_mouse(window_t window, int x, int y, int buttons)
{
    const BrowserDocument *doc = browser_document();
    int width = 0, height = 0;
    uint32_t columns, visible_rows, page_row, page_col, offset;
    (void)buttons;
    window_get_client_size(window, &width, &height);
    if (y >= 7 && y < 38) {
        if (x >= 7 && x < 36) {
            if (browser_history_index > 0) {
                --browser_history_index;
                browser_start_fetch(browser_history[browser_history_index], 0);
            }
        } else if (x >= 39 && x < 68) {
            if (browser_history_index + 1 < (int32_t)browser_history_count) {
                ++browser_history_index;
                browser_start_fetch(browser_history[browser_history_index], 0);
            }
        } else if (x >= 71 && x < 100) browser_start_fetch(browser_url, 0);
        else if (x >= 105) browser_begin_address_edit();
        return;
    }
    if (y < BROWSER_PAGE_TOP || y >= height - BROWSER_STATUS_H) return;
    if (width <= BROWSER_MARGIN_X * 2) return;
    columns = (uint32_t)(width - BROWSER_MARGIN_X * 2) / BROWSER_CELL_W;
    if (!columns) columns = 1u;
    visible_rows = height > BROWSER_PAGE_TOP + BROWSER_STATUS_H ?
        (uint32_t)(height - BROWSER_PAGE_TOP - BROWSER_STATUS_H) / BROWSER_CELL_H : 1u;
    page_row = browser_scroll + (uint32_t)(y - BROWSER_PAGE_TOP) / BROWSER_CELL_H;
    page_col = x > BROWSER_MARGIN_X ? (uint32_t)(x - BROWSER_MARGIN_X) / BROWSER_CELL_W : 0u;
    if (page_row >= browser_scroll + visible_rows || page_col >= columns) return;
    offset = browser_offset_at(page_row, page_col, columns);
    for (uint32_t i = 0; i < doc->link_count; ++i) {
        if (offset >= doc->links[i].start && offset < doc->links[i].end) {
            browser_navigate_link(doc->links[i].url);
            return;
        }
    }
}

int main(int argc, char **argv, char **envp)
{
    window_config_t config;
    int sw = (int)gfx_width();
    int sh = (int)gfx_height();
    (void)argc; (void)argv; (void)envp;

    if (sw < 640) sw = 640;
    if (sh < 480) sh = 480;
    config.title = "IPSOS Browser";
    config.width = sw > 1100 ? 1000 : sw - 80;
    config.height = sh > 760 ? 680 : sh - 80;
    config.x = (sw - config.width) / 2;
    config.y = (sh - config.height) / 2;
    config.visible = 1;

    browser_window = window_create(&config);
    if (!browser_window) return 1;
    window_set_render_callback(browser_window, browser_render);
    window_set_input_callbacks(browser_window, browser_key, browser_mouse);
    window_invalidate(browser_window);
    browser_start_fetch(browser_url, 1);

    while (window_is_open(browser_window)) {
        /* exec_elf() waits for this app's task group and suspends the
           terminal task, which normally drains the PS/2 queue.  Browser must
           therefore poll the public non-blocking readKey() API itself.  The
           API returns char, so cast through unsigned char to preserve the
           extended navigation-key values (0x80..0xA8). */
        {
            int key;
            while ((key = (unsigned char)readKey()) != 0)
                browser_key(browser_window, key);
        }
        browser_poll_fetch();
        task_sleep(16u);
    }
    window_destroy(browser_window);
    browser_window = 0;
    return 0;
}
