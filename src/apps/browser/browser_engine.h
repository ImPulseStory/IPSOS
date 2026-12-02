#ifndef IPSOS_BROWSER_ENGINE_H
#define IPSOS_BROWSER_ENGINE_H

#include <stdint.h>

#define BROWSER_ENGINE_TEXT_CAP 32768u
#define BROWSER_ENGINE_LINK_CAP 64u
#define BROWSER_ENGINE_URL_CAP  256u
#define BROWSER_ENGINE_SCRIPT_CAP 8u
#define BROWSER_BG_TRANSPARENT  0xFFFFFFFFu

#define BROWSER_TEXT_BOLD      0x01u
#define BROWSER_TEXT_UNDERLINE 0x02u
#define BROWSER_TEXT_STRIKE     0x04u

struct BrowserEngineLink {
    uint32_t start;
    uint32_t end;
    char url[BROWSER_ENGINE_URL_CAP];
};

typedef struct BrowserDocument {
    char text[BROWSER_ENGINE_TEXT_CAP];
    uint32_t colors[BROWSER_ENGINE_TEXT_CAP];
    uint32_t backgrounds[BROWSER_ENGINE_TEXT_CAP];
    uint8_t flags[BROWSER_ENGINE_TEXT_CAP];
    uint8_t alignments[BROWSER_ENGINE_TEXT_CAP];
    struct BrowserEngineLink links[BROWSER_ENGINE_LINK_CAP];
    uint32_t length;
    uint32_t link_count;
} BrowserDocument;

/* A bounded, text-grid HTML/CSS renderer for the IPSOS 8x16 console GUI. */
int browser_engine_parse(BrowserDocument *document, const char *html,
                         const char *external_css, uint32_t default_color);
uint32_t browser_engine_collect_stylesheets(const char *html,
                                            char urls[][BROWSER_ENGINE_URL_CAP],
                                            uint32_t capacity);
uint32_t browser_engine_collect_scripts(const char *html,
                                       char urls[][BROWSER_ENGINE_URL_CAP],
                                       uint32_t capacity);
int browser_engine_find_base_href(const char *html, char *url, uint32_t capacity);
int browser_engine_extract_title(const char *html, char *title, uint32_t capacity);

#endif
