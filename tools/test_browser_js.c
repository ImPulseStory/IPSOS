#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/apps/browser/browser_engine.h"
#include "../src/apps/browser/browser_js.h"

static int contains(const char *text, const char *needle)
{
    return strstr(text, needle) != 0;
}

int main(void)
{
    static char output[8192];
    BrowserDocument doc;
    BrowserJsExternalScript external;
    char title[BROWSER_JS_TITLE_CAP];
    uint32_t scripts = 0;
    const char *html =
        "<!doctype html><html><head><title>Before</title></head><body>"
        "<style>.active { text-transform: uppercase; } .added { text-transform: uppercase; } .via-set { text-transform: uppercase; }"
        ".mount { text-transform: uppercase; }</style>"
        "<div id='mount'>Waiting</div><p id=plain>Old text</p>"
        "<div id=class-target>class change</div><div id=set-target>set attribute</div>"
        "<div id=style-target>inline style</div>"
        "<div id='dynamic-style' style='color: #111111'>dynamic style</div>"
        "<p id='query-target'>Before selector</p>"
        "<div id=hide-target>should hide</div>"
        "<script>const appName = 'IPSOS';</script>"
        "<script>"
        "document.title = 'Updated ' + appName;"
        "document.getElementById('mount').innerHTML = '<strong>' + appName + ' DOM works</strong>';"
        "document.getElementById('plain').textContent = '<b>literal</b> & safe';"
        "document.getElementById('class-target').className = 'active';"
        "document.getElementById('class-target').classList.add('added');"
        "document.getElementById('class-target').classList.toggle('toggled');"
        "document.getElementById('class-target').classList.remove('active');"
        "document.getElementById('set-target').setAttribute('class', 'via-set');"
        "document.getElementById('style-target').setAttribute('style', 'color: #ff0000; text-transform: uppercase');"
        "document.getElementById('dynamic-style').style.color = '#00ff00';"
        "document.getElementById('dynamic-style').style.textTransform = 'uppercase';"
        "document.querySelector('#query-target').innerText = 'query selector works';"
        "document.getElementById('hide-target').setAttribute('hidden', '');"
        "document.write('<p>document.write ' + appName + ' works</p>');"
        "alert('unsupported statement is skipped');"
        "</script><p id=tail>Tail after script</p></body></html>";

    assert(browser_js_process_html(html, output, sizeof(output), title,
                                   sizeof(title), &scripts) == 0);
    assert(scripts == 2u);
    assert(strcmp(title, "Updated IPSOS") == 0);
    assert(contains(output, "IPSOS DOM works"));
    assert(contains(output, "query selector works"));
    assert(contains(output, "&lt;b&gt;literal&lt;/b&gt; &amp; safe"));
    assert(contains(output, "document.write IPSOS works"));
    assert(contains(output, "class=\"added toggled\""));
    assert(contains(output, "class=\"via-set\""));
    assert(contains(output, "text-transform: uppercase"));
    assert(contains(output, "<p id=tail>Tail after script</p>"));
    assert(browser_engine_parse(&doc, output, "#mount strong { color: #008800; }", 0x202020u) == 0);
    assert(contains(doc.text, "IPSOS DOM works"));
    assert(contains(doc.text, "<b>literal</b> & safe"));
    assert(contains(doc.text, "document.write IPSOS works"));
    assert(contains(doc.text, "CLASS CHANGE"));
    assert(contains(doc.text, "SET ATTRIBUTE"));
    assert(contains(doc.text, "INLINE STYLE"));
    assert(contains(doc.text, "DYNAMIC STYLE"));
    assert(contains(doc.text, "query selector works"));
    assert(contains(doc.text, "Tail after script"));
    assert(!contains(doc.text, "should hide"));
    {
        const char *inline_text = strstr(doc.text, "INLINE STYLE");
        assert(inline_text != 0);
        assert(doc.colors[(uint32_t)(inline_text - doc.text)] == 0xff0000u);
    }
    {
        const char *dynamic_text = strstr(doc.text, "DYNAMIC STYLE");
        assert(dynamic_text != 0);
        assert(doc.colors[(uint32_t)(dynamic_text - doc.text)] == 0x00ff00u);
    }

    memset(&external, 0, sizeof(external));
    strcpy(external.url, "assets/app.js");
    strcpy(external.source,
           "const externalName = 'external';"
           "document.getElementById('external-target').textContent = externalName + ' JS works';");
    external.length = (uint32_t)strlen(external.source);
    {
        const char *external_html =
            "<html><body><p id='external-target'>Before</p>"
            "<script type='application/json' src='assets/data.json'>{\"ready\":true}</script>"
            "<script type='module' src='assets/app.mjs'>document.title = 'module must not run';</script>"
            "<script type='text/plain'>document.title = 'plain text must not run';</script>"
            "<script type='text/javascript' src='assets/app.js'></script>"
            "<script>document.title = externalName + ' loaded';</script>"
            "</body></html>";
        char external_output[4096];
        char external_title[BROWSER_JS_TITLE_CAP];
        char script_urls[2][BROWSER_ENGINE_URL_CAP];
        uint32_t external_executed = 0;
        uint32_t found_scripts = browser_engine_collect_scripts(
            external_html, script_urls, 2u);
        assert(found_scripts == 1u);
        assert(strcmp(script_urls[0], "assets/app.js") == 0);
        assert(browser_js_process_html_with_external(
            external_html, external_output, sizeof(external_output),
            external_title, sizeof(external_title), &external_executed,
            &external, 1u) == 0);
        assert(external_executed == 2u);
        assert(strcmp(external_title, "external loaded") == 0);
        assert(contains(external_output, "external JS works"));
        assert(browser_engine_parse(&doc, external_output, 0, 0x202020u) == 0);
        assert(contains(doc.text, "external JS works"));
    }

    {
        const char *typed_html =
            "<html><body><p id='typed'>unchanged</p>"
            "<script type='application/json'>document.title = 'JSON is data';"
            "document.getElementById('typed').textContent = 'executed';</script>"
            "<script type='text/plain'>document.title = 'plain text';</script>"
            "<script type='module'>document.title = 'module';</script>"
            "<script type='application/ecmascript'>document.title = 'classic';</script>"
            "</body></html>";
        char typed_output[2048];
        char typed_title[BROWSER_JS_TITLE_CAP];
        uint32_t typed_executed = 0;
        assert(browser_js_process_html(typed_html, typed_output, sizeof(typed_output),
                                       typed_title, sizeof(typed_title), &typed_executed) == 0);
        assert(typed_executed == 1u);
        assert(strcmp(typed_title, "classic") == 0);
        assert(contains(typed_output, "textContent = 'executed'"));
        assert(browser_engine_parse(&doc, typed_output, 0, 0x202020u) == 0);
        assert(contains(doc.text, "unchanged"));
        assert(!contains(doc.text, "executed"));
    }

    puts("browser JS bootstrap/external-script tests: PASS");
    return 0;
}
