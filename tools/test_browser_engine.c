#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/apps/browser/browser_engine.h"

static uint32_t find_offset(const BrowserDocument *doc, const char *needle)
{
    const char *p = strstr(doc->text, needle);
    assert(p != 0);
    return (uint32_t)(p - doc->text);
}

static int has_text(const BrowserDocument *doc, const char *needle)
{
    return strstr(doc->text, needle) != 0;
}

int main(void)
{
    BrowserDocument doc;
    char title[96], base[BROWSER_ENGINE_URL_CAP];
    char styles[4][BROWSER_ENGINE_URL_CAP];
    uint32_t count, offset;
    const char *html =
        "<!doctype html><html><head><meta charset=\"utf-8\"><link rel=\"stylesheet\" href=\"site.css\">"
        "<title>Demo &amp; More</title>"
        "<style>body { color: #dddddd; text-align: center; }"
        "h1 { color: #ff0000; font-weight: bold; }"
        ".clearreset { background-color: #445566; background-color: transparent; text-align: left; }"
        "@media screen { h2 { color: #123456; } }"
        "@media print { h2 { color: #ff00ff; } }"
        "a { color: #0000ff; text-decoration: underline; }"
        ".gone { display: none; }"
        ".strike { text-decoration: line-through; }"
        ".capitalize { text-transform: capitalize; }"
        ".alpha-list { list-style-type: lower-alpha; }"
        ".circle-list { list-style-type: circle; }"
        ".indented { text-indent: 24px; }"
        ".justified { text-align: justify; }"
        "div > span { background-color: #112233; }"
        "#wrap .mid > a.special { color: rgb(0, 170, 0); }"
        "input[type=\"text\"] { color: #00ff00; }"
        "@media screen { h2 { color: rgba(18, 52, 86, 1); } }"
        "@media print { h2 { color: #ff00ff; } }</style>"
        "</head><body><h1>Hi &amp; welcome</h1>"
        "<p class=\"note clearreset\">Hello <a href=\"/go?a=1&amp;b=2\">link</a></p>"
        "<h2>Screen media</h2>"
        "<p><span class=\"strike\">Removed by CSS</span> <del>Deleted semantically</del></p>"
        "<p><span class=\"capitalize\">ipsos browser engine</span> <mark>Important</mark></p>"
        "<p class=\"indented\">Indented paragraph</p>"
        "<p class=\"justified\">This paragraph has several words that should spread across wrapped lines.</p>"
        "<ol class=\"alpha-list\"><li>Alpha item</li><li>Beta item</li></ol>"
        "<ul class=\"circle-list\"><li>Circle item</li></ul>"
        "<div><span>child</span><section><span>deep</span></section></div>"
        "<div class=\"gone\">must not appear</div>"
        "<div id=\"wrap\"><div class=\"mid\"><a class=\"special\" href=\"/target\">Target</a></div></div>"
        "<ol><li>First</li><li>Second</li></ol>"
        "<table><tr><th>Name</th><th>Value</th></tr><tr><td>Mode</td><td>Ready</td></tr></table>"
        "<pre>a  b\n  c</pre>"
        "<script>var should_not_appear = 1; '<link rel=stylesheet href=bad.css>';</script>"
        "<noscript>Scripts are disabled</noscript>"
        "<form><input type=\"text\" placeholder=\"Your name\"><input type=\"checkbox\" checked>"
        "<select><option>One</option><option>Two</option></select></form></body></html>";
    const char *css = "p.note { color: #778899 /* simple declaration comment */; }";

    assert(browser_engine_parse(&doc, html, css, 0xeeeeeeu) == 0);
    assert(has_text(&doc, "Hi & welcome"));
    assert(has_text(&doc, "Hello link"));
    assert(has_text(&doc, "child"));
    assert(has_text(&doc, "deep"));
    assert(has_text(&doc, "Target"));
    assert(has_text(&doc, "1. First"));
    assert(has_text(&doc, "2. Second"));
    assert(has_text(&doc, "Name | Value"));
    assert(has_text(&doc, "Mode | Ready"));
    assert(has_text(&doc, "a  b\n  c"));
    assert(has_text(&doc, "Scripts are disabled"));
    assert(has_text(&doc, "[Your name]"));
    assert(has_text(&doc, "[x]"));
    assert(has_text(&doc, "[(One)(Two)]"));
    assert(!has_text(&doc, "Demo & More")); /* <title> must not be in body text. */
    assert(!has_text(&doc, "must not appear"));
    assert(!has_text(&doc, "should_not_appear"));
    assert(doc.link_count == 2u);
    assert(strcmp(doc.links[0].url, "/go?a=1&b=2") == 0);

    offset = find_offset(&doc, "Hi & welcome");
    assert(doc.colors[offset] == 0xff0000u);
    assert(doc.flags[offset] & BROWSER_TEXT_BOLD);
    assert(doc.alignments[offset] == 1u);

    offset = find_offset(&doc, "link");
    assert(doc.colors[offset] == 0x0000ffu);
    assert(doc.flags[offset] & BROWSER_TEXT_UNDERLINE);
    assert(doc.links[0].start <= offset && doc.links[0].end > offset);

    offset = find_offset(&doc, "child");
    assert(doc.backgrounds[offset] == 0x112233u);
    offset = find_offset(&doc, "Hello");
    assert(doc.backgrounds[offset] == BROWSER_BG_TRANSPARENT);
    assert(doc.alignments[offset] == 0u);
    offset = find_offset(&doc, "Screen media");
    assert(doc.colors[offset] == 0x123456u);
    offset = find_offset(&doc, "Removed by CSS");
    assert(doc.flags[offset] & BROWSER_TEXT_STRIKE);
    offset = find_offset(&doc, "Deleted semantically");
    assert(doc.flags[offset] & BROWSER_TEXT_STRIKE);
    assert(has_text(&doc, "Ipsos Browser Engine"));
    assert(has_text(&doc, "a. Alpha item"));
    assert(has_text(&doc, "b. Beta item"));
    assert(has_text(&doc, "o Circle item"));
    offset = find_offset(&doc, "Important");
    assert(doc.backgrounds[offset] == 0xFFFF88u);
    offset = find_offset(&doc, "Target");
    assert(doc.colors[offset] == 0x00aa00u);
    offset = find_offset(&doc, "Indented paragraph");
    assert(offset >= 3u && doc.text[offset - 1u] == ' ' &&
           doc.text[offset - 2u] == ' ' && doc.text[offset - 3u] == ' ');
    offset = find_offset(&doc, "This paragraph");
    assert(doc.alignments[offset] == 3u);

    {
        const char *semantic_html =
            "<html><body><dl><dt>Term</dt><dd>Definition</dd></dl>"
            "<figure><figcaption>Figure caption</figcaption><p>Figure body</p></figure>"
            "<p><u>Underlined</u> <ins>Inserted</ins> <h6>Heading six</h6></p>"
            "<div>Before<br><wbr><input type='checkbox' checked>After</div>"
            "<div>Void tags <source src='a'><track src='b'> remain visible</div>"
            "</body></html>";
        assert(browser_engine_parse(&doc, semantic_html, 0, 0xeeeeeeu) == 0);
        assert(has_text(&doc, "Term\n  Definition"));
        assert(has_text(&doc, "- Figure caption"));
        assert(has_text(&doc, "Figure body"));
        assert(has_text(&doc, "Underlined"));
        assert(has_text(&doc, "Inserted"));
        assert(has_text(&doc, "Heading six"));
        assert(has_text(&doc, "Before\n[x]After"));
        assert(has_text(&doc, "Void tags remain visible"));
        offset = find_offset(&doc, "Term");
        assert(doc.flags[offset] & BROWSER_TEXT_BOLD);
        offset = find_offset(&doc, "Underlined");
        assert(doc.flags[offset] & BROWSER_TEXT_UNDERLINE);
        offset = find_offset(&doc, "Inserted");
        assert(doc.flags[offset] & BROWSER_TEXT_UNDERLINE);
        offset = find_offset(&doc, "Heading six");
        assert(doc.flags[offset] & BROWSER_TEXT_BOLD);
    }

    assert(browser_engine_find_base_href(
        "<html><head><script>var x='<base href=\"/bad/\">';</script>"
        "<base href='../assets/'></head><body>x</body></html>",
        base, sizeof(base)) == 0);
    assert(strcmp(base, "../assets/") == 0);
    assert(browser_engine_extract_title(html, title, sizeof(title)) == 0);
    assert(strcmp(title, "Demo & More") == 0);

    count = browser_engine_collect_stylesheets(
        "<script>var x='<link rel=stylesheet href=bad.css>';</script>"
        "<link REL='StyleSheet' href='/a.css'><link rel='stylesheet alternate' href='b.css'>",
        styles, 4u);
    assert(count == 2u);
    assert(strcmp(styles[0], "/a.css") == 0);
    assert(strcmp(styles[1], "b.css") == 0);

    puts("browser engine tests: PASS");
    return 0;
}
