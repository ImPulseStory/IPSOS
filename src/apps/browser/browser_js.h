#ifndef IPSOS_BROWSER_JS_H
#define IPSOS_BROWSER_JS_H

#include <stdint.h>

#define BROWSER_JS_TITLE_CAP 128u
#define BROWSER_JS_EXTERNAL_LIMIT 4u
#define BROWSER_JS_EXTERNAL_URL_CAP 256u
#define BROWSER_JS_EXTERNAL_SOURCE_CAP 4096u

typedef struct BrowserJsExternalScript {
    char url[BROWSER_JS_EXTERNAL_URL_CAP];
    char source[BROWSER_JS_EXTERNAL_SOURCE_CAP];
    uint32_t length;
} BrowserJsExternalScript;

/*
 * A deliberately small, bounded inline-script interpreter (not ECMAScript).
 * It supports simple string variables across inline scripts, concatenation,
 * document.write/title, and a limited getElementById mutation subset including
 * classList operations, setAttribute, simple #id querySelector, innerText,
 * and selected inline style property writes.
 * Unsupported statements are skipped; this is not a security sandbox.
 */
int browser_js_process_html(const char *input, char *output, uint32_t capacity,
                            char *title_override, uint32_t title_capacity,
                            uint32_t *executed_scripts);
int browser_js_process_html_with_external(
    const char *input, char *output, uint32_t capacity,
    char *title_override, uint32_t title_capacity,
    uint32_t *executed_scripts,
    const BrowserJsExternalScript *external_scripts,
    uint32_t external_script_count);

#endif
