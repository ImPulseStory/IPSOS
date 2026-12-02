#include "browser_engine.h"
#include <stddef.h>
#include <string.h>

#define CSS_RULE_LIMIT 64u
#define CSS_SELECTOR_CAP 112u
#define CSS_DECL_CAP 384u
#define HTML_STACK_LIMIT 32u
#define HTML_TAG_CAP 320u
#define HTML_ATTR_CAP 224u
#define HTML_NAME_CAP 32u
#define HTML_VALUE_CAP 192u

#define STYLE_BOLD      0x01u
#define STYLE_UNDERLINE 0x02u
#define STYLE_BLOCK     0x04u
#define STYLE_HIDDEN    0x08u
#define STYLE_UPPER     0x10u
#define STYLE_LOWER     0x20u
#define STYLE_PRESERVE  0x40u
#define STYLE_STRIKE    0x80u
#define STYLE_COLOR_SET 0x80u

struct CssStyle {
    uint32_t color;
    uint32_t background;
    uint8_t has_color;
    uint8_t has_background;
    uint8_t background_set;
    uint8_t align_set;
    uint8_t flags;
    uint8_t set_flags;
    uint8_t decoration_set;
    uint8_t transform_set;
    uint8_t transform;
    uint8_t align;
    uint8_t margin_top;
    uint8_t margin_bottom;
    uint8_t text_indent;
    uint8_t text_indent_set;
    uint8_t list_style_type;
    uint8_t list_style_set;
};

struct CssRule {
    char selector[CSS_SELECTOR_CAP];
    struct CssStyle style;
    uint16_t specificity;
};

struct HtmlNode {
    char tag[HTML_NAME_CAP];
    char class_name[HTML_VALUE_CAP];
    char id[HTML_NAME_CAP];
    char href[BROWSER_ENGINE_URL_CAP];
    char attrs[HTML_ATTR_CAP];
    struct CssStyle style;
    uint32_t link_start;
    uint16_t child_count;
    uint16_t sibling_index;
    uint16_t list_counter;
    uint8_t table_cells;
    uint8_t hidden;
    uint8_t link_active;
};

static struct CssRule css_rules[CSS_RULE_LIMIT];
static uint32_t css_rule_count;
static uint32_t css_default_color;

static char lower_ascii(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static int equal_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (lower_ascii(*a) != lower_ascii(*b)) return 0;
        ++a; ++b;
    }
    return *a == '\0' && *b == '\0';
}

static int contains_ci(const char *text, const char *needle)
{
    uint32_t n;
    if (!text || !needle || !*needle) return 0;
    n = (uint32_t)strlen(needle);
    while (*text) {
        uint32_t i = 0;
        if (strlen(text) >= n) {
            while (i < n && lower_ascii(text[i]) == lower_ascii(needle[i])) ++i;
            if (i == n) return 1;
        }
        ++text;
    }
    return 0;
}

static void copy_trim(char *out, uint32_t capacity, const char *src, uint32_t length)
{
    uint32_t begin = 0;
    if (!capacity) return;
    while (begin < length && is_space(src[begin])) ++begin;
    while (length > begin && is_space(src[length - 1u])) --length;
    if (length - begin >= capacity) length = begin + capacity - 1u;
    memcpy(out, src + begin, length - begin);
    out[length - begin] = '\0';
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = lower_ascii(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int decode_entity(const char *p, uint32_t *consumed, char *out)
{
    static const struct { const char *name; char value; } entities[] = {
        {"amp;", '&'}, {"lt;", '<'}, {"gt;", '>'}, {"quot;", '"'},
        {"apos;", '\''}, {"nbsp;", ' '}, {"mdash;", '-'}, {"ndash;", '-'},
        {"hellip;", '.'}, {"copy;", '?'}, {"reg;", '?'}, {"trade;", '?'}
    };
    if (*p == '#') {
        const char *start = p;
        uint32_t value = 0, digits = 0, base = 10u;
        int d;
        ++p;
        if (*p == 'x' || *p == 'X') { base = 16u; ++p; }
        while (*p) {
            d = base == 16u ? hex_digit(*p) : ((*p >= '0' && *p <= '9') ? *p - '0' : -1);
            if (d < 0 || (uint32_t)d >= base) break;
            if (value <= 0x10FFFFu) value = value * base + (uint32_t)d;
            ++p; ++digits;
        }
        if (digits && *p == ';') {
            *consumed = (uint32_t)(p - start) + 1u;
            *out = (value >= 32u && value <= 126u) ? (char)value : '?';
            return 1;
        }
        return 0;
    }
    for (uint32_t i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
        uint32_t n = (uint32_t)strlen(entities[i].name);
        if (strncmp(p, entities[i].name, n) == 0) {
            *consumed = n;
            *out = entities[i].value;
            return 1;
        }
    }
    return 0;
}

static int parse_rgb_component(const char **cursor, uint32_t *component)
{
    const char *p = *cursor;
    uint32_t value = 0;
    int percent = 0;
    while (is_space(*p)) ++p;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        value = value * 10u + (uint32_t)(*p - '0');
        if (value > 1000u) value = 1000u;
        ++p;
    }
    if (*p == '%') { percent = 1; ++p; }
    while (is_space(*p)) ++p;
    if (percent) value = (value * 255u + 50u) / 100u;
    if (value > 255u) value = 255u;
    *component = value;
    *cursor = p;
    return 1;
}

static int parse_rgb_function(const char *value, uint32_t *color)
{
    const char *p;
    uint32_t r, g, b;
    if (strncmp(value, "rgb(", 4u) == 0) p = value + 4u;
    else if (strncmp(value, "rgba(", 5u) == 0) p = value + 5u;
    else return 0;
    if (!parse_rgb_component(&p, &r) || *p++ != ',' ||
        !parse_rgb_component(&p, &g) || *p++ != ',' ||
        !parse_rgb_component(&p, &b)) return 0;
    while (is_space(*p)) ++p;
    if (*p == ',') {
        /* Alpha is ignored: the current framebuffer uses opaque RGB888. */
        ++p;
        while (*p && *p != ')') ++p;
    }
    while (is_space(*p)) ++p;
    if (*p != ')') return 0;
    *color = (r << 16) | (g << 8) | b;
    return 1;
}

static int parse_color(const char *value, uint32_t *color)
{
    uint32_t r, g, b;
    if (!value || !color) return 0;
    while (is_space(*value)) ++value;
    if (strncmp(value, "rgb(", 4u) == 0 || strncmp(value, "rgba(", 5u) == 0)
        return parse_rgb_function(value, color);
    if (*value == '#') {
        int digits[6];
        ++value;
        if (strlen(value) == 3u) {
            for (int i = 0; i < 3; ++i) {
                digits[i] = hex_digit(value[i]);
                if (digits[i] < 0) return 0;
            }
            r = (uint32_t)digits[0] * 17u;
            g = (uint32_t)digits[1] * 17u;
            b = (uint32_t)digits[2] * 17u;
        } else {
            if (strlen(value) < 6u) return 0;
            for (int i = 0; i < 6; ++i) {
                digits[i] = hex_digit(value[i]);
                if (digits[i] < 0) return 0;
            }
            r = (uint32_t)(digits[0] * 16 + digits[1]);
            g = (uint32_t)(digits[2] * 16 + digits[3]);
            b = (uint32_t)(digits[4] * 16 + digits[5]);
        }
        *color = (r << 16) | (g << 8) | b;
        return 1;
    }
    if (equal_ci(value, "black")) *color = 0x000000u;
    else if (equal_ci(value, "white")) *color = 0xFFFFFFu;
    else if (equal_ci(value, "red")) *color = 0xFF0000u;
    else if (equal_ci(value, "green")) *color = 0x008000u;
    else if (equal_ci(value, "blue")) *color = 0x0000FFu;
    else if (equal_ci(value, "yellow")) *color = 0xFFFF00u;
    else if (equal_ci(value, "orange")) *color = 0xFFA500u;
    else if (equal_ci(value, "purple")) *color = 0x800080u;
    else if (equal_ci(value, "gray") || equal_ci(value, "grey")) *color = 0x808080u;
    else if (equal_ci(value, "silver")) *color = 0xC0C0C0u;
    else if (equal_ci(value, "navy")) *color = 0x000080u;
    else if (equal_ci(value, "teal")) *color = 0x008080u;
    else if (equal_ci(value, "aqua") || equal_ci(value, "cyan")) *color = 0x00FFFFu;
    else if (equal_ci(value, "fuchsia") || equal_ci(value, "magenta")) *color = 0xFF00FFu;
    else if (equal_ci(value, "lime")) *color = 0x00FF00u;
    else return 0;
    return 1;
}

static uint8_t parse_spacing(const char *value)
{
    uint32_t v = 0;
    while (*value && (*value < '0' || *value > '9')) ++value;
    while (*value >= '0' && *value <= '9') {
        v = v * 10u + (uint32_t)(*value - '0');
        if (v > 64u) { v = 64u; break; }
        ++value;
    }
    v = (v + 15u) / 16u;
    return (uint8_t)(v > 4u ? 4u : v);
}

static uint8_t parse_text_indent(const char *value)
{
    uint32_t pixels = 0;
    while (*value && (*value < '0' || *value > '9')) ++value;
    while (*value >= '0' && *value <= '9') {
        pixels = pixels * 10u + (uint32_t)(*value - '0');
        if (pixels >= 128u) { pixels = 128u; break; }
        ++value;
    }
    /* The browser uses 8-pixel monospace cells, not a proportional box model. */
    pixels = (pixels + 7u) / 8u;
    return (uint8_t)(pixels > 16u ? 16u : pixels);
}

static uint8_t parse_list_style(const char *value)
{
    if (equal_ci(value, "disc")) return 1u;
    if (equal_ci(value, "circle")) return 2u;
    if (equal_ci(value, "square")) return 3u;
    if (equal_ci(value, "decimal") || equal_ci(value, "decimal-leading-zero")) return 4u;
    if (equal_ci(value, "lower-alpha") || equal_ci(value, "lower-latin")) return 5u;
    if (equal_ci(value, "upper-alpha") || equal_ci(value, "upper-latin")) return 6u;
    if (equal_ci(value, "none")) return 7u;
    return 0u;
}

static void apply_property(struct CssStyle *style, const char *property, const char *value)
{
    uint32_t color;
    if (equal_ci(property, "color")) {
        if (parse_color(value, &color)) {
            style->color = color;
            style->has_color = 1u;
            style->set_flags |= STYLE_COLOR_SET;
        }
    } else if (equal_ci(property, "background") || equal_ci(property, "background-color")) {
        style->background_set = 1u;
        if (equal_ci(value, "transparent")) {
            style->background = BROWSER_BG_TRANSPARENT;
            style->has_background = 0u;
        } else if (parse_color(value, &color)) {
            style->background = color;
            style->has_background = 1u;
        }
    } else if (equal_ci(property, "font-weight")) {
        style->set_flags |= STYLE_BOLD;
        if (equal_ci(value, "bold") || equal_ci(value, "bolder") ||
            (value[0] >= '6' && value[0] <= '9')) style->flags |= STYLE_BOLD;
        else style->flags &= (uint8_t)~STYLE_BOLD;
    } else if (equal_ci(property, "text-decoration")) {
        style->set_flags |= STYLE_UNDERLINE;
        style->decoration_set = 1u;
        if (contains_ci(value, "underline")) style->flags |= STYLE_UNDERLINE;
        else style->flags &= (uint8_t)~STYLE_UNDERLINE;
        if (contains_ci(value, "line-through")) style->flags |= STYLE_STRIKE;
        else style->flags &= (uint8_t)~STYLE_STRIKE;
    } else if (equal_ci(property, "display")) {
        style->set_flags |= STYLE_BLOCK | STYLE_HIDDEN;
        if (equal_ci(value, "none")) style->flags |= STYLE_HIDDEN;
        else style->flags &= (uint8_t)~STYLE_HIDDEN;
        if (equal_ci(value, "block") || equal_ci(value, "list-item")) style->flags |= STYLE_BLOCK;
        else if (equal_ci(value, "inline") || equal_ci(value, "inline-block"))
            style->flags &= (uint8_t)~STYLE_BLOCK;
    } else if (equal_ci(property, "text-transform")) {
        style->transform_set = 1u;
        if (equal_ci(value, "uppercase")) style->transform = 1u;
        else if (equal_ci(value, "lowercase")) style->transform = 2u;
        else if (equal_ci(value, "capitalize")) style->transform = 3u;
        else style->transform = 0u;
    } else if (equal_ci(property, "white-space")) {
        style->set_flags |= STYLE_PRESERVE;
        if (equal_ci(value, "pre") || equal_ci(value, "pre-wrap")) style->flags |= STYLE_PRESERVE;
        else style->flags &= (uint8_t)~STYLE_PRESERVE;
    } else if (equal_ci(property, "text-align")) {
        style->align_set = 1u;
        if (equal_ci(value, "center")) style->align = 1u;
        else if (equal_ci(value, "right")) style->align = 2u;
        else if (equal_ci(value, "justify")) style->align = 3u;
        else style->align = 0u;
    } else if (equal_ci(property, "margin") || equal_ci(property, "margin-top")) {
        style->margin_top = parse_spacing(value);
        if (equal_ci(property, "margin")) style->margin_bottom = style->margin_top;
    } else if (equal_ci(property, "margin-bottom")) {
        style->margin_bottom = parse_spacing(value);
    } else if (equal_ci(property, "text-indent")) {
        style->text_indent = parse_text_indent(value);
        style->text_indent_set = 1u;
    } else if (equal_ci(property, "list-style-type")) {
        style->list_style_type = parse_list_style(value);
        style->list_style_set = 1u;
    }
}

static void parse_declarations(struct CssStyle *style, const char *text, uint32_t length)
{
    uint32_t i = 0;
    while (i < length) {
        char property[40], value[112];
        uint32_t start;
        char quote = 0;
        while (i < length && (is_space(text[i]) || text[i] == ';')) ++i;
        start = i;
        while (i < length && text[i] != ':' && text[i] != ';') ++i;
        if (i >= length || text[i] != ':') {
            while (i < length && text[i] != ';') ++i;
            continue;
        }
        copy_trim(property, sizeof(property), text + start, i - start);
        ++i;
        start = i;
        while (i < length) {
            if (quote) {
                if (text[i] == quote && (i == 0u || text[i - 1u] != '\\')) quote = 0;
            } else if (text[i] == '\'' || text[i] == '"') quote = text[i];
            else if (text[i] == ';') break;
            ++i;
        }
        copy_trim(value, sizeof(value), text + start, i - start);
        if (property[0] && value[0]) apply_property(style, property, value);
        if (i < length) ++i;
    }
}

static uint16_t selector_specificity(const char *selector)
{
    uint32_t score = 0;
    for (uint32_t i = 0; selector[i]; ++i) {
        if (selector[i] == '#') score += 100u;
        else if (selector[i] == '.' || selector[i] == '[' || selector[i] == ':') score += 10u;
        else if ((selector[i] >= 'a' && selector[i] <= 'z') ||
                 (selector[i] >= 'A' && selector[i] <= 'Z')) {
            if (i == 0u || is_space(selector[i - 1u]) || selector[i - 1u] == '>') score += 1u;
        }
    }
    return (uint16_t)(score > 65535u ? 65535u : score);
}

static uint32_t strip_css_comments(char *out, uint32_t capacity,
                                   const char *input, uint32_t length)
{
    uint32_t i = 0, used = 0;
    char quote = 0;
    if (!capacity) return 0;
    while (i < length && used + 1u < capacity) {
        if (quote) {
            out[used++] = input[i];
            if (input[i] == quote && (i == 0u || input[i - 1u] != '\\')) quote = 0;
            ++i;
        } else if (input[i] == '\'' || input[i] == '"') {
            quote = input[i];
            out[used++] = input[i++];
        } else if (input[i] == '/' && i + 1u < length && input[i + 1u] == '*') {
            i += 2u;
            while (i + 1u < length && !(input[i] == '*' && input[i + 1u] == '/')) ++i;
            if (i + 1u < length) i += 2u;
            if (used && !is_space(out[used - 1u]) && used + 1u < capacity) out[used++] = ' ';
        } else {
            out[used++] = input[i++];
        }
    }
    out[used] = '\0';
    return used;
}

static void add_css_rule(const char *selectors, uint32_t selector_length,
                         const char *declarations, uint32_t declaration_length)
{
    char cleaned[CSS_DECL_CAP];
    uint32_t cleaned_length = strip_css_comments(cleaned, sizeof(cleaned),
                                                  declarations, declaration_length);
    uint32_t start = 0;
    while (start < selector_length && css_rule_count < CSS_RULE_LIMIT) {
        uint32_t end = start;
        struct CssRule rule;
        while (end < selector_length && selectors[end] != ',') ++end;
        memset(&rule, 0, sizeof(rule));
        copy_trim(rule.selector, sizeof(rule.selector), selectors + start, end - start);
        if (rule.selector[0] && rule.selector[0] != '@') {
            parse_declarations(&rule.style, cleaned, cleaned_length);
            rule.specificity = selector_specificity(rule.selector);
            {
                uint32_t pos = 0;
                while (pos < css_rule_count && css_rules[pos].specificity <= rule.specificity) ++pos;
                for (uint32_t j = css_rule_count; j > pos; --j) css_rules[j] = css_rules[j - 1u];
                css_rules[pos] = rule;
                ++css_rule_count;
            }
        }
        start = end + 1u;
    }
}

static uint32_t find_matching_brace(const char *css, uint32_t open)
{
    uint32_t i = open + 1u, depth = 1u;
    char quote = 0;
    while (css[i] && depth) {
        if (quote) {
            if (css[i] == quote && (i == 0u || css[i - 1u] != '\\')) quote = 0;
            ++i;
        } else if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
        } else if (css[i] == '/' && css[i + 1u] == '*') {
            i += 2u;
            while (css[i] && !(css[i] == '*' && css[i + 1u] == '/')) ++i;
            if (css[i]) i += 2u;
        } else if (css[i] == '{') { ++depth; ++i; }
        else if (css[i] == '}') { --depth; ++i; }
        else ++i;
    }
    return depth ? 0u : i - 1u;
}

static void parse_stylesheet(const char *css)
{
    uint32_t i = 0;
    if (!css) return;
    while (css[i] && css_rule_count < CSS_RULE_LIMIT) {
        uint32_t selector_start, open, close;
        while (is_space(css[i]) || css[i] == ';') ++i;
        if (!css[i]) break;
        if (css[i] == '/' && css[i + 1u] == '*') {
            i += 2u;
            while (css[i] && !(css[i] == '*' && css[i + 1u] == '/')) ++i;
            if (css[i]) i += 2u;
            continue;
        }
        if (css[i] == '@') {
            char prelude[160];
            uint32_t at_start = i;
            while (css[i] && css[i] != ';' && css[i] != '{') ++i;
            if (css[i] == '{') {
                close = find_matching_brace(css, i);
                if (!close) break;
                copy_trim(prelude, sizeof(prelude), css + at_start, i - at_start);
                /* This renderer targets screen output; feature queries are treated as matching. */
                if (contains_ci(prelude, "@media") && !contains_ci(prelude, "print") &&
                    !contains_ci(prelude, "speech") && !contains_ci(prelude, "not screen")) {
                    char nested[2048];
                    uint32_t n = close - i - 1u;
                    if (n >= sizeof(nested)) n = sizeof(nested) - 1u;
                    memcpy(nested, css + i + 1u, n); nested[n] = '\0';
                    parse_stylesheet(nested);
                }
                i = close + 1u;
            } else if (css[i]) ++i;
            continue;
        }
        selector_start = i;
        while (css[i] && css[i] != '{') ++i;
        if (!css[i]) break;
        open = i++;
        close = find_matching_brace(css, open);
        if (!close) break;
        add_css_rule(css + selector_start, open - selector_start,
                     css + open + 1u, close - open - 1u);
        i = close + 1u;
    }
}

static int attr_read(const char *attrs, const char *wanted, char *out, uint32_t capacity)
{
    const char *p = attrs;
    if (out && capacity) out[0] = '\0';
    while (*p) {
        char key[HTML_NAME_CAP];
        uint32_t k = 0, v = 0;
        char quote = 0;
        int matches;
        while (is_space(*p) || *p == '/') ++p;
        if (!*p) break;
        while (*p && !is_space(*p) && *p != '=' && *p != '/' && *p != '>') {
            if (k + 1u < sizeof(key)) key[k++] = *p;
            ++p;
        }
        key[k] = '\0';
        matches = equal_ci(key, wanted);
        while (is_space(*p)) ++p;
        if (*p != '=') {
            if (matches) return 1;
            if (*p) ++p;
            continue;
        }
        ++p;
        while (is_space(*p)) ++p;
        if (*p == '\'' || *p == '"') quote = *p++;
        while (*p && (quote ? *p != quote : !is_space(*p) && *p != '>')) {
            if (*p == '&') {
                uint32_t consumed = 0; char decoded;
                if (decode_entity(p + 1u, &consumed, &decoded)) {
                    if (matches && out && capacity && v + 1u < capacity) out[v++] = decoded;
                    p += consumed + 1u;
                    continue;
                }
            }
            if (matches && out && capacity && v + 1u < capacity) out[v++] = *p;
            ++p;
        }
        if (quote && *p == quote) ++p;
        if (matches) {
            if (out && capacity) out[v] = '\0';
            return 1;
        }
    }
    return 0;
}

static int class_has_token(const char *classes, const char *token)
{
    const char *p = classes;
    uint32_t n = (uint32_t)strlen(token);
    while (*p) {
        const char *start;
        while (is_space(*p)) ++p;
        start = p;
        while (*p && !is_space(*p)) ++p;
        if ((uint32_t)(p - start) == n && strncmp(start, token, n) == 0) return 1;
    }
    return 0;
}

static int simple_selector_match(const struct HtmlNode *node, const char *sel, uint32_t length)
{
    uint32_t i = 0, n = 0;
    char tag[HTML_NAME_CAP];
    while (i < length && is_space(sel[i])) ++i;
    if (i < length && sel[i] == '*') ++i;
    else {
        while (i < length && !is_space(sel[i]) && sel[i] != '.' && sel[i] != '#' &&
               sel[i] != '[' && sel[i] != ':') {
            if (n + 1u < sizeof(tag)) tag[n++] = sel[i];
            ++i;
        }
        tag[n] = '\0';
        if (n && !equal_ci(tag, node->tag)) return 0;
    }
    while (i < length) {
        if (sel[i] == '.') {
            char value[HTML_VALUE_CAP]; uint32_t start = ++i;
            while (i < length && sel[i] != '.' && sel[i] != '#' && sel[i] != '[' && sel[i] != ':') ++i;
            copy_trim(value, sizeof(value), sel + start, i - start);
            if (!class_has_token(node->class_name, value)) return 0;
        } else if (sel[i] == '#') {
            char value[HTML_NAME_CAP]; uint32_t start = ++i;
            while (i < length && sel[i] != '.' && sel[i] != '#' && sel[i] != '[' && sel[i] != ':') ++i;
            copy_trim(value, sizeof(value), sel + start, i - start);
            if (strcmp(node->id, value) != 0) return 0;
        } else if (sel[i] == '[') {
            char name[HTML_NAME_CAP], value[HTML_VALUE_CAP], actual[HTML_VALUE_CAP];
            uint32_t start = ++i; char quote = 0;
            while (i < length && sel[i] != ']' && sel[i] != '=' && !is_space(sel[i])) ++i;
            copy_trim(name, sizeof(name), sel + start, i - start);
            while (i < length && is_space(sel[i])) ++i;
            if (i < length && sel[i] == '=') {
                ++i; while (i < length && is_space(sel[i])) ++i;
                if (i < length && (sel[i] == '\'' || sel[i] == '"')) quote = sel[i++];
                start = i;
                while (i < length && (quote ? sel[i] != quote : sel[i] != ']')) ++i;
                copy_trim(value, sizeof(value), sel + start, i - start);
                if (quote && i < length) ++i;
                if (!attr_read(node->attrs, name, actual, sizeof(actual)) || !equal_ci(actual, value)) return 0;
            } else if (!attr_read(node->attrs, name, 0, 0u)) return 0;
            while (i < length && sel[i] != ']') ++i;
            if (i < length) ++i;
        } else if (sel[i] == ':') {
            char pseudo[32]; uint32_t start = ++i;
            while (i < length && ((sel[i] >= 'a' && sel[i] <= 'z') || (sel[i] >= 'A' && sel[i] <= 'Z') || sel[i] == '-')) ++i;
            copy_trim(pseudo, sizeof(pseudo), sel + start, i - start);
            if (equal_ci(pseudo, "first-child")) {
                if (node->sibling_index != 1u) return 0;
            } else if (equal_ci(pseudo, "last-child")) {
                /* Last-child is evaluated after parent parsing and is intentionally omitted. */
                return 0;
            } else if (equal_ci(pseudo, "checked")) {
                if (!attr_read(node->attrs, "checked", 0, 0u)) return 0;
            } else if (equal_ci(pseudo, "disabled")) {
                if (!attr_read(node->attrs, "disabled", 0, 0u)) return 0;
            } else if (equal_ci(pseudo, "link")) {
                if (!equal_ci(node->tag, "a") || !node->href[0]) return 0;
            } else if (equal_ci(pseudo, "nth-child")) {
                char arg[16]; uint32_t arg_start;
                if (i >= length || sel[i] != '(') return 0;
                arg_start = ++i;
                while (i < length && sel[i] != ')') ++i;
                copy_trim(arg, sizeof(arg), sel + arg_start, i - arg_start);
                if (i < length) ++i;
                if (equal_ci(arg, "odd")) {
                    if (!node->sibling_index || !(node->sibling_index & 1u)) return 0;
                } else if (equal_ci(arg, "even")) {
                    if (node->sibling_index & 1u) return 0;
                } else {
                    uint32_t number = 0;
                    for (uint32_t a = 0; arg[a]; ++a) {
                        if (arg[a] < '0' || arg[a] > '9') return 0;
                        number = number * 10u + (uint32_t)(arg[a] - '0');
                    }
                    if (number != node->sibling_index) return 0;
                }
            } else return 0;
        } else ++i;
    }
    return 1;
}

static int selector_match(const struct HtmlNode *stack, uint32_t depth, const char *selector)
{
    uint32_t n = (uint32_t)strlen(selector), split = n, right_start;
    char quote = 0;
    int bracket = 0, direct = 0;
    char left[CSS_SELECTOR_CAP];

    /* Find the final top-level descendant/child combinator. */
    while (split) {
        char c = selector[split - 1u];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (bracket && (c == '\'' || c == '"')) {
            quote = c;
        } else if (c == ']') {
            bracket = 1;
        } else if (c == '[') {
            bracket = 0;
        } else if (!bracket && (is_space(c) || c == '>')) {
            break;
        }
        --split;
    }
    right_start = split;
    while (right_start < n && (is_space(selector[right_start]) || selector[right_start] == '>')) ++right_start;
    if (!simple_selector_match(&stack[depth], selector + right_start, n - right_start)) return 0;
    if (!split) return 1;

    while (split && is_space(selector[split - 1u])) --split;
    if (split && selector[split - 1u] == '>') { direct = 1; --split; }
    while (split && is_space(selector[split - 1u])) --split;
    if (!split) return 1;
    copy_trim(left, sizeof(left), selector, split);
    if (direct) {
        return depth > 0u && selector_match(stack, depth - 1u, left);
    }
    for (uint32_t ancestor = depth; ancestor > 0u; --ancestor)
        if (selector_match(stack, ancestor - 1u, left)) return 1;
    return 0;
}

static void merge_style(struct CssStyle *dst, const struct CssStyle *src)
{
    if (src->has_color) { dst->color = src->color; dst->has_color = 1u; }
    if (src->background_set) {
        dst->background = src->background;
        dst->has_background = src->has_background;
        dst->background_set = 1u;
    }
    if (src->align_set) { dst->align = src->align; dst->align_set = 1u; }
    if (src->transform_set) { dst->transform = src->transform; dst->transform_set = 1u; }
    dst->flags = (uint8_t)((dst->flags & (uint8_t)~src->set_flags) | (src->flags & src->set_flags));
    if (src->decoration_set) {
        dst->flags = (uint8_t)((dst->flags & (uint8_t)~(STYLE_UNDERLINE | STYLE_STRIKE)) |
                               (src->flags & (STYLE_UNDERLINE | STYLE_STRIKE)));
        dst->decoration_set = 1u;
    }
    dst->set_flags |= src->set_flags;
    if (src->margin_top) dst->margin_top = src->margin_top;
    if (src->margin_bottom) dst->margin_bottom = src->margin_bottom;
    if (src->text_indent_set) {
        dst->text_indent = src->text_indent;
        dst->text_indent_set = 1u;
    }
    if (src->list_style_set) {
        dst->list_style_type = src->list_style_type;
        dst->list_style_set = 1u;
    }
}

static void style_for_node(struct HtmlNode *stack, uint32_t depth, const char *inline_style)
{
    struct CssStyle *style = &stack[depth].style;
    if (depth) {
        uint8_t own_block = style->flags & STYLE_BLOCK;
        style->color = stack[depth - 1u].style.color;
        style->has_color = stack[depth - 1u].style.has_color;
        style->flags = (uint8_t)(own_block | (stack[depth - 1u].style.flags &
                        (STYLE_BOLD | STYLE_UNDERLINE | STYLE_STRIKE | STYLE_UPPER | STYLE_LOWER | STYLE_PRESERVE)));
        style->align = stack[depth - 1u].style.align;
        style->transform = stack[depth - 1u].style.transform;
        style->text_indent = stack[depth - 1u].style.text_indent;
        style->text_indent_set = stack[depth - 1u].style.text_indent_set;
        style->list_style_type = stack[depth - 1u].style.list_style_type;
        style->list_style_set = stack[depth - 1u].style.list_style_set;
    }
    for (uint32_t i = 0; i < css_rule_count; ++i)
        if (selector_match(stack, depth, css_rules[i].selector)) merge_style(style, &css_rules[i].style);
    if (inline_style && *inline_style) parse_declarations(style, inline_style, (uint32_t)strlen(inline_style));
}

static int is_block_tag(const char *tag)
{
    static const char *const blocks[] = {
        "html", "body", "main", "article", "section", "header", "footer",
        "nav", "aside", "div", "p", "h1", "h2", "h3", "h4", "h5",
        "h6", "ul", "ol", "li", "pre", "blockquote", "form", "table",
        "tr", "hr", "noscript", "dl", "dt", "dd", "figure", "figcaption",
        "address", "details", "summary"
    };
    for (uint32_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i)
        if (equal_ci(tag, blocks[i])) return 1;
    return 0;
}

static int is_void_tag(const char *tag)
{
    static const char *const tags[] = {
        "area", "base", "br", "col", "embed", "hr", "img", "input",
        "link", "meta", "param", "source", "track", "wbr"
    };
    for (uint32_t i = 0; i < sizeof(tags) / sizeof(tags[0]); ++i)
        if (equal_ci(tag, tags[i])) return 1;
    return 0;
}

static void doc_append(BrowserDocument *doc, char c, uint32_t color, uint32_t bg,
                       uint8_t flags, uint8_t align)
{
    uint32_t n = doc->length;
    if (n + 1u >= BROWSER_ENGINE_TEXT_CAP || c == '\r') return;
    if (c == '\t') c = ' ';
    if (c == '\n') {
        if (!(flags & STYLE_PRESERVE) && (!n || doc->text[n - 1u] == '\n')) return;
    } else if (!(flags & STYLE_PRESERVE) && c == ' ' &&
               (!n || doc->text[n - 1u] == '\n' || doc->text[n - 1u] == ' ')) return;
    doc->text[n] = c;
    doc->colors[n] = color;
    doc->backgrounds[n] = bg;
    doc->flags[n] = (uint8_t)(((flags & STYLE_BOLD) ? BROWSER_TEXT_BOLD : 0u) |
                              ((flags & STYLE_UNDERLINE) ? BROWSER_TEXT_UNDERLINE : 0u) |
                              ((flags & STYLE_STRIKE) ? BROWSER_TEXT_STRIKE : 0u));
    doc->alignments[n] = align;
    doc->length = n + 1u;
}

static void doc_newline(BrowserDocument *doc, uint32_t color)
{
    if (doc->length && doc->text[doc->length - 1u] != '\n')
        doc_append(doc, '\n', color, BROWSER_BG_TRANSPARENT, 0u, 0u);
}

static void doc_force_newline(BrowserDocument *doc, uint32_t color)
{
    uint32_t n = doc->length;
    if (n + 1u >= BROWSER_ENGINE_TEXT_CAP) return;
    doc->text[n] = '\n'; doc->colors[n] = color;
    doc->backgrounds[n] = BROWSER_BG_TRANSPARENT; doc->flags[n] = 0u; doc->alignments[n] = 0u;
    doc->length = n + 1u;
}

static void doc_link(BrowserDocument *doc, uint32_t start, uint32_t end, const char *url)
{
    struct BrowserEngineLink *link;
    if (!url || !url[0] || start >= end || doc->link_count >= BROWSER_ENGINE_LINK_CAP) return;
    link = &doc->links[doc->link_count++];
    link->start = start; link->end = end;
    strncpy(link->url, url, sizeof(link->url) - 1u);
    link->url[sizeof(link->url) - 1u] = '\0';
}

static int read_tag(const char *html, uint32_t *offset, char *tag, uint32_t capacity,
                    int *closing, int *self_closing)
{
    uint32_t i = *offset, n = 0; char quote = 0;
    if (html[i] != '<') return 0;
    ++i;
    if (html[i] == '!' || html[i] == '?') {
        if (html[i] == '!' && html[i + 1u] == '-' && html[i + 2u] == '-') {
            i += 3u;
            while (html[i] && !(html[i] == '-' && html[i + 1u] == '-' && html[i + 2u] == '>')) ++i;
            if (html[i]) i += 3u;
        } else {
            while (html[i] && html[i] != '>') ++i;
            if (html[i]) ++i;
        }
        *offset = i; return 2;
    }
    *closing = html[i] == '/'; if (*closing) ++i;
    while (is_space(html[i])) ++i;
    while (html[i] && html[i] != '>' && n + 1u < capacity) {
        if (!quote && (html[i] == '\'' || html[i] == '"')) quote = html[i];
        else if (quote && html[i] == quote) quote = 0;
        tag[n++] = html[i++];
    }
    while (html[i] && html[i] != '>') ++i;
    if (html[i] == '>') ++i;
    while (n && is_space(tag[n - 1u])) --n;
    *self_closing = n && tag[n - 1u] == '/'; if (*self_closing) --n;
    tag[n] = '\0'; *offset = i; return 1;
}

static void skip_raw(const char *html, uint32_t *offset, const char *tag_name)
{
    uint32_t i = *offset, name_len = (uint32_t)strlen(tag_name);
    while (html[i]) {
        if (html[i] == '<' && html[i + 1u] == '/') {
            uint32_t p = i + 2u, n = 0;
            while (is_space(html[p])) ++p;
            while (n < name_len && lower_ascii(html[p]) == lower_ascii(tag_name[n])) { ++p; ++n; }
            if (n == name_len && (is_space(html[p]) || html[p] == '>')) { *offset = i; return; }
        }
        ++i;
    }
    *offset = i;
}

static void parse_tag_fields(struct HtmlNode *node, const char *tag)
{
    uint32_t i = 0, n = 0;
    while (tag[i] && !is_space(tag[i]) && tag[i] != '/') {
        if (n + 1u < sizeof(node->tag)) node->tag[n++] = lower_ascii(tag[i]);
        ++i;
    }
    node->tag[n] = '\0';
    strncpy(node->attrs, tag + i, sizeof(node->attrs) - 1u);
    node->attrs[sizeof(node->attrs) - 1u] = '\0';
    (void)attr_read(node->attrs, "class", node->class_name, sizeof(node->class_name));
    (void)attr_read(node->attrs, "id", node->id, sizeof(node->id));
    (void)attr_read(node->attrs, "href", node->href, sizeof(node->href));
    node->hidden = equal_ci(node->tag, "head") || equal_ci(node->tag, "script") ||
                   equal_ci(node->tag, "style") || equal_ci(node->tag, "title") ||
                   equal_ci(node->tag, "meta") || equal_ci(node->tag, "link") ||
                   equal_ci(node->tag, "base") || attr_read(node->attrs, "hidden", 0, 0u);
    if (is_block_tag(node->tag)) node->style.flags |= STYLE_BLOCK;
}

static void doc_append_alpha_counter(BrowserDocument *doc, uint32_t value,
                                     uint32_t color, uint32_t bg, uint8_t flags,
                                     uint8_t align, int upper);

static void parse_document(BrowserDocument *doc, const char *html)
{
    struct HtmlNode stack[HTML_STACK_LIMIT];
    uint32_t depth = 0, i = 0;
    uint32_t color = css_default_color, bg = BROWSER_BG_TRANSPARENT;
    uint8_t flags = 0;
    uint8_t transform = 0;
    memset(stack, 0, sizeof(stack));
    while (html[i] && doc->length + 2u < BROWSER_ENGINE_TEXT_CAP) {
        if (depth && stack[depth].hidden && html[i] != '<') { ++i; continue; }
        if (html[i] == '<') {
            char tag[HTML_TAG_CAP]; int closing = 0, self = 0;
            int r = read_tag(html, &i, tag, sizeof(tag), &closing, &self);
            if (r == 2) continue;
            if (!r) { doc_append(doc, html[i++], color, bg, flags, depth ? stack[depth].style.align : 0u); continue; }
            if (closing) {
                char name[HTML_NAME_CAP]; uint32_t n = 0;
                while (tag[n] && !is_space(tag[n])) { if (n + 1u < sizeof(name)) name[n] = lower_ascii(tag[n]); ++n; }
                name[n < sizeof(name) ? n : sizeof(name) - 1u] = '\0';
                for (uint32_t d = depth + 1u; d > 0u; --d) {
                    uint32_t idx = d - 1u;
                    if (equal_ci(stack[idx].tag, name)) {
                        if (stack[idx].link_active) doc_link(doc, stack[idx].link_start, doc->length, stack[idx].href);
                        if (equal_ci(stack[idx].tag, "option")) doc_append(doc, ')', color, bg, flags, stack[idx].style.align);
                        if (equal_ci(stack[idx].tag, "select")) doc_append(doc, ']', color, bg, flags, stack[idx].style.align);
                        if (stack[idx].style.flags & STYLE_BLOCK) {
                            doc_newline(doc, color);
                            for (uint8_t m = 0; m < stack[idx].style.margin_bottom; ++m) doc_force_newline(doc, color);
                        }
                        depth = idx ? idx - 1u : 0u;
                        break;
                    }
                }
                if (depth) {
                    color = stack[depth].style.has_color ? stack[depth].style.color : css_default_color;
                    bg = stack[depth].style.has_background ? stack[depth].style.background : BROWSER_BG_TRANSPARENT;
                    flags = stack[depth].style.flags;
                    transform = stack[depth].style.transform;
                } else { color = css_default_color; bg = BROWSER_BG_TRANSPARENT; flags = 0; transform = 0; }
                continue;
            }
            if (depth + 1u >= HTML_STACK_LIMIT) continue;
            {
                uint16_t sibling = ++stack[depth].child_count;
                ++depth;
                memset(&stack[depth], 0, sizeof(stack[depth]));
                stack[depth].sibling_index = sibling;
            }
            parse_tag_fields(&stack[depth], tag);
            {
                char inline_style[HTML_VALUE_CAP]; inline_style[0] = '\0';
                (void)attr_read(stack[depth].attrs, "style", inline_style, sizeof(inline_style));
                if (depth) {
                    stack[depth].style.color = color;
                    stack[depth].style.has_color = 1u;
                }
                style_for_node(stack, depth, inline_style);
            }
            if (stack[depth - 1u].hidden || (stack[depth].style.flags & STYLE_HIDDEN)) stack[depth].hidden = 1u;
            if (stack[depth].hidden) {
                if (!self && (equal_ci(stack[depth].tag, "script") ||
                              equal_ci(stack[depth].tag, "style") ||
                              equal_ci(stack[depth].tag, "title"))) {
                    skip_raw(html, &i, stack[depth].tag);
                } else if (self || is_void_tag(stack[depth].tag)) {
                    /* meta/link are void tags; they must not hide following siblings. */
                    --depth;
                }
                continue;
            }
            if (stack[depth].style.flags & STYLE_BLOCK) {
                doc_newline(doc, color);
                for (uint8_t m = 0; m < stack[depth].style.margin_top; ++m) doc_force_newline(doc, color);
            }
            color = stack[depth].style.has_color ? stack[depth].style.color : css_default_color;
            bg = stack[depth].style.has_background ? stack[depth].style.background : BROWSER_BG_TRANSPARENT;
            flags = stack[depth].style.flags;
            transform = stack[depth].style.transform;
            if (equal_ci(stack[depth].tag, "mark") && !stack[depth].style.background_set) {
                bg = 0xFFFF88u;
                stack[depth].style.background = bg;
                stack[depth].style.has_background = 1u;
            }
            if (equal_ci(stack[depth].tag, "b") || equal_ci(stack[depth].tag, "strong") ||
                equal_ci(stack[depth].tag, "h1") || equal_ci(stack[depth].tag, "h2") ||
                equal_ci(stack[depth].tag, "h3") || equal_ci(stack[depth].tag, "h4") ||
                equal_ci(stack[depth].tag, "h5") || equal_ci(stack[depth].tag, "h6") ||
                equal_ci(stack[depth].tag, "th") || equal_ci(stack[depth].tag, "dt") ||
                equal_ci(stack[depth].tag, "summary")) flags |= STYLE_BOLD;
            if (equal_ci(stack[depth].tag, "s") || equal_ci(stack[depth].tag, "del") ||
                equal_ci(stack[depth].tag, "strike")) flags |= STYLE_STRIKE;
            if (equal_ci(stack[depth].tag, "u") || equal_ci(stack[depth].tag, "ins"))
                flags |= STYLE_UNDERLINE;
            if (equal_ci(stack[depth].tag, "pre") || equal_ci(stack[depth].tag, "textarea")) flags |= STYLE_PRESERVE;
            if (stack[depth].style.flags & STYLE_BLOCK) {
                uint8_t indent = stack[depth].style.text_indent;
                if (equal_ci(stack[depth].tag, "dd") && indent < 2u) indent = 2u;
                for (uint8_t spaces = 0; spaces < indent; ++spaces)
                    doc_append(doc, ' ', color, bg, (uint8_t)(flags | STYLE_PRESERVE), stack[depth].style.align);
            }
            if (equal_ci(stack[depth].tag, "figcaption")) {
                doc_append(doc, '-', color, bg, flags, stack[depth].style.align);
                doc_append(doc, ' ', color, bg, flags, stack[depth].style.align);
            }
            if (equal_ci(stack[depth].tag, "a")) {
                if (!(stack[depth].style.set_flags & STYLE_COLOR_SET)) color = 0x68B7FFu;
                if (!(stack[depth].style.set_flags & STYLE_UNDERLINE)) flags |= STYLE_UNDERLINE;
                stack[depth].link_active = stack[depth].href[0] != '\0';
                stack[depth].link_start = doc->length;
            }
            if (equal_ci(stack[depth].tag, "br")) doc_newline(doc, color);
            else if (equal_ci(stack[depth].tag, "hr")) {
                doc_newline(doc, color);
                for (uint32_t d = 0; d < 40u; ++d) doc_append(doc, '-', color, bg, flags, stack[depth].style.align);
                doc_newline(doc, color);
            } else if (equal_ci(stack[depth].tag, "li")) {
                uint32_t ld = depth;
                uint8_t marker = 0u;
                while (ld > 0u && !equal_ci(stack[ld - 1u].tag, "ol") && !equal_ci(stack[ld - 1u].tag, "ul")) --ld;
                if (ld > 0u) {
                    struct HtmlNode *list = &stack[ld - 1u];
                    marker = list->style.list_style_set ? list->style.list_style_type :
                             (equal_ci(list->tag, "ol") ? 4u : 1u);
                    if (marker == 4u || marker == 5u || marker == 6u) {
                        uint32_t value = ++list->list_counter;
                        if (marker == 5u || marker == 6u)
                            doc_append_alpha_counter(doc, value, color, bg, flags,
                                                     stack[depth].style.align, marker == 6u);
                        else {
                            char digits[10]; uint32_t dn = 0;
                            do { digits[dn++] = (char)('0' + value % 10u); value /= 10u; }
                            while (value && dn < sizeof(digits));
                            while (dn) doc_append(doc, digits[--dn], color, bg, flags,
                                                  stack[depth].style.align);
                        }
                        doc_append(doc, '.', color, bg, flags, stack[depth].style.align);
                    } else if (marker == 1u) doc_append(doc, '*', color, bg, flags, stack[depth].style.align);
                    else if (marker == 2u) doc_append(doc, 'o', color, bg, flags, stack[depth].style.align);
                    else if (marker == 3u) doc_append(doc, '#', color, bg, flags, stack[depth].style.align);
                }
                if (marker != 7u) doc_append(doc, ' ', color, bg, flags, stack[depth].style.align);
            } else if (equal_ci(stack[depth].tag, "td") || equal_ci(stack[depth].tag, "th")) {
                uint32_t rd = depth;
                while (rd > 0u && !equal_ci(stack[rd - 1u].tag, "tr")) --rd;
                if (rd > 0u) {
                    if (stack[rd - 1u].table_cells++) {
                        doc_append(doc, ' ', color, bg, flags, stack[depth].style.align);
                        doc_append(doc, '|', color, bg, flags, stack[depth].style.align);
                        doc_append(doc, ' ', color, bg, flags, stack[depth].style.align);
                    }
                }
            } else if (equal_ci(stack[depth].tag, "blockquote")) {
                doc_append(doc, '>', color, bg, flags, stack[depth].style.align);
                doc_append(doc, ' ', color, bg, flags, stack[depth].style.align);
            } else if (equal_ci(stack[depth].tag, "img")) {
                char alt[96];
                if (attr_read(stack[depth].attrs, "alt", alt, sizeof(alt)) && alt[0]) {
                    doc_append(doc, '[', color, bg, flags, stack[depth].style.align);
                    for (uint32_t a = 0; alt[a]; ++a) doc_append(doc, alt[a], color, bg, flags, stack[depth].style.align);
                    doc_append(doc, ']', color, bg, flags, stack[depth].style.align);
                }
            } else if (equal_ci(stack[depth].tag, "input")) {
                char type[24], value[80], ph[80];
                type[0] = value[0] = ph[0] = '\0';
                (void)attr_read(stack[depth].attrs, "type", type, sizeof(type));
                (void)attr_read(stack[depth].attrs, "value", value, sizeof(value));
                (void)attr_read(stack[depth].attrs, "placeholder", ph, sizeof(ph));
                if (!equal_ci(type, "hidden")) {
                    const char *label = ph[0] ? ph : value;
                    doc_append(doc, '[', color, bg, flags, stack[depth].style.align);
                    if (equal_ci(type, "checkbox")) doc_append(doc, attr_read(stack[depth].attrs, "checked", 0, 0u) ? 'x' : ' ', color, bg, flags, stack[depth].style.align);
                    else if (equal_ci(type, "radio")) doc_append(doc, attr_read(stack[depth].attrs, "checked", 0, 0u) ? '*' : ' ', color, bg, flags, stack[depth].style.align);
                    else {
                        if (!label[0]) label = equal_ci(type, "submit") ? "Submit" : "input";
                        for (uint32_t a = 0; label[a]; ++a) doc_append(doc, label[a], color, bg, flags, stack[depth].style.align);
                    }
                    doc_append(doc, ']', color, bg, flags, stack[depth].style.align);
                }
            } else if (equal_ci(stack[depth].tag, "select")) doc_append(doc, '[', color, bg, flags, stack[depth].style.align);
            else if (equal_ci(stack[depth].tag, "option")) doc_append(doc, '(', color, bg, flags, stack[depth].style.align);

            if (self || is_void_tag(stack[depth].tag)) {
                if (stack[depth].style.flags & STYLE_BLOCK) doc_newline(doc, color);
                --depth;
                if (depth) {
                    color = stack[depth].style.has_color ? stack[depth].style.color : css_default_color;
                    bg = stack[depth].style.has_background ? stack[depth].style.background : BROWSER_BG_TRANSPARENT;
                    flags = stack[depth].style.flags;
                    transform = stack[depth].style.transform;
                }
            }
            continue;
        }
        if (html[i] == '&') {
            uint32_t consumed = 0; char decoded;
            if (decode_entity(html + i + 1u, &consumed, &decoded)) {
                if (transform == 1u) decoded = (decoded >= 'a' && decoded <= 'z') ? (char)(decoded - 32) : decoded;
                else if (transform == 2u) decoded = lower_ascii(decoded);
                else if (transform == 3u && ((decoded >= 'a' && decoded <= 'z') ||
                         (decoded >= 'A' && decoded <= 'Z')) &&
                         (!doc->length || !((doc->text[doc->length - 1u] >= 'a' && doc->text[doc->length - 1u] <= 'z') ||
                                            (doc->text[doc->length - 1u] >= 'A' && doc->text[doc->length - 1u] <= 'Z') ||
                                            (doc->text[doc->length - 1u] >= '0' && doc->text[doc->length - 1u] <= '9'))))
                    decoded = (decoded >= 'a' && decoded <= 'z') ? (char)(decoded - 32) : decoded;
                doc_append(doc, decoded, color, bg, flags, depth ? stack[depth].style.align : 0u);
                i += consumed + 1u;
                continue;
            }
        }
        {
            char c = html[i++];
            if (transform == 1u) c = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
            else if (transform == 2u) c = lower_ascii(c);
            else if (transform == 3u && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) &&
                     (!doc->length || !((doc->text[doc->length - 1u] >= 'a' && doc->text[doc->length - 1u] <= 'z') ||
                                        (doc->text[doc->length - 1u] >= 'A' && doc->text[doc->length - 1u] <= 'Z') ||
                                        (doc->text[doc->length - 1u] >= '0' && doc->text[doc->length - 1u] <= '9'))))
                c = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
            doc_append(doc, c, color, bg, flags, depth ? stack[depth].style.align : 0u);
        }
    }
    while (doc->length && (doc->text[doc->length - 1u] == ' ' || doc->text[doc->length - 1u] == '\n')) --doc->length;
    doc->text[doc->length] = '\0';
}

static void doc_append_alpha_counter(BrowserDocument *doc, uint32_t value,
                                     uint32_t color, uint32_t bg, uint8_t flags,
                                     uint8_t align, int upper)
{
    char digits[8];
    uint32_t count = 0;
    if (!value) value = 1u;
    while (value && count < sizeof(digits)) {
        uint32_t rem = (value - 1u) % 26u;
        digits[count++] = (char)((upper ? 'A' : 'a') + rem);
        value = (value - 1u) / 26u;
    }
    while (count) doc_append(doc, digits[--count], color, bg, flags, align);
}

int browser_engine_parse(BrowserDocument *doc, const char *html, const char *external_css, uint32_t default_color)
{
    static char inline_css[8192];
    uint32_t i = 0, used = 0;
    if (!doc || !html) return -1;
    memset(doc, 0, sizeof(*doc));
    css_default_color = default_color;
    css_rule_count = 0;
    parse_stylesheet(external_css);
    inline_css[0] = '\0';
    while (html[i] && used + 1u < sizeof(inline_css)) {
        if (html[i] == '<') {
            char tag[HTML_TAG_CAP]; int closing = 0, self = 0;
            int r = read_tag(html, &i, tag, sizeof(tag), &closing, &self);
            if (r == 1 && !closing) {
                struct HtmlNode node; uint32_t start;
                memset(&node, 0, sizeof(node)); parse_tag_fields(&node, tag);
                if (equal_ci(node.tag, "style") && !self) {
                    start = i;
                    skip_raw(html, &i, "style");
                    while (start < i && used + 1u < sizeof(inline_css)) inline_css[used++] = html[start++];
                    inline_css[used] = '\0';
                } else if (equal_ci(node.tag, "script") && !self) {
                    skip_raw(html, &i, "script");
                }
            }
        } else ++i;
    }
    parse_stylesheet(inline_css);
    parse_document(doc, html);
    return 0;
}

uint32_t browser_engine_collect_stylesheets(const char *html, char urls[][BROWSER_ENGINE_URL_CAP], uint32_t capacity)
{
    uint32_t i = 0, count = 0;
    if (!html || !urls || !capacity) return 0;
    while (html[i] && count < capacity) {
        if (html[i] == '<') {
            char tag[HTML_TAG_CAP]; int closing = 0, self = 0;
            int r = read_tag(html, &i, tag, sizeof(tag), &closing, &self);
            if (r == 1 && !closing) {
                struct HtmlNode node; char rel[64], href[BROWSER_ENGINE_URL_CAP];
                memset(&node, 0, sizeof(node)); parse_tag_fields(&node, tag);
                if (equal_ci(node.tag, "link") && attr_read(node.attrs, "rel", rel, sizeof(rel)) &&
                    attr_read(node.attrs, "href", href, sizeof(href)) && contains_ci(rel, "stylesheet") && href[0]) {
                    strncpy(urls[count], href, BROWSER_ENGINE_URL_CAP - 1u);
                    urls[count][BROWSER_ENGINE_URL_CAP - 1u] = '\0';
                    ++count;
                } else if (!self && (equal_ci(node.tag, "script") || equal_ci(node.tag, "style"))) {
                    skip_raw(html, &i, node.tag);
                }
            }
        } else ++i;
    }
    return count;
}

static int classic_script_type(const char *type)
{
    char normalized[48];
    uint32_t n = 0;
    if (!type || !type[0]) return 1;
    while (type[n] && type[n] != ';' && n + 1u < sizeof(normalized)) {
        if (!is_space(type[n])) normalized[n] = lower_ascii(type[n]);
        else normalized[n] = ' ';
        ++n;
    }
    normalized[n] = '\0';
    while (n && is_space(normalized[n - 1u])) normalized[--n] = '\0';
    while (n && is_space(normalized[0])) {
        memmove(normalized, normalized + 1u, n);
        --n;
    }
    return !n || equal_ci(normalized, "text/javascript") ||
           equal_ci(normalized, "application/javascript") ||
           equal_ci(normalized, "text/ecmascript") ||
           equal_ci(normalized, "application/ecmascript") ||
           equal_ci(normalized, "application/x-javascript");
}

uint32_t browser_engine_collect_scripts(const char *html,
                                       char urls[][BROWSER_ENGINE_URL_CAP],
                                       uint32_t capacity)
{
    uint32_t i = 0, count = 0;
    if (!html || !urls || !capacity) return 0;
    while (html[i] && count < capacity) {
        if (html[i] == '<') {
            char tag[HTML_TAG_CAP];
            int closing = 0, self = 0;
            int r = read_tag(html, &i, tag, sizeof(tag), &closing, &self);
            if (r == 1 && !closing) {
                struct HtmlNode node;
                char src[BROWSER_ENGINE_URL_CAP], type[48];
                memset(&node, 0, sizeof(node));
                parse_tag_fields(&node, tag);
                type[0] = '\0';
                (void)attr_read(node.attrs, "type", type, sizeof(type));
                if (equal_ci(node.tag, "script") && classic_script_type(type) &&
                    attr_read(node.attrs, "src", src, sizeof(src)) && src[0]) {
                    strncpy(urls[count], src, BROWSER_ENGINE_URL_CAP - 1u);
                    urls[count][BROWSER_ENGINE_URL_CAP - 1u] = '\0';
                    ++count;
                }
                if (!self && (equal_ci(node.tag, "script") || equal_ci(node.tag, "style")))
                    skip_raw(html, &i, node.tag);
            }
        } else ++i;
    }
    return count;
}

int browser_engine_find_base_href(const char *html, char *url, uint32_t capacity)
{
    uint32_t i = 0;
    if (!html || !url || capacity < 2u) return -1;
    url[0] = '\0';
    while (html[i]) {
        if (html[i] == '<') {
            char tag[HTML_TAG_CAP]; int closing = 0, self = 0;
            int r = read_tag(html, &i, tag, sizeof(tag), &closing, &self);
            if (r == 1 && !closing) {
                struct HtmlNode node; char href[BROWSER_ENGINE_URL_CAP];
                memset(&node, 0, sizeof(node)); parse_tag_fields(&node, tag);
                if (equal_ci(node.tag, "base") && attr_read(node.attrs, "href", href, sizeof(href)) && href[0]) {
                    strncpy(url, href, capacity - 1u); url[capacity - 1u] = '\0'; return 0;
                }
                if (!self && (equal_ci(node.tag, "script") || equal_ci(node.tag, "style"))) skip_raw(html, &i, node.tag);
            }
        } else ++i;
    }
    return -1;
}

int browser_engine_extract_title(const char *html, char *title, uint32_t capacity)
{
    uint32_t i = 0, used = 0; int pending_space = 0;
    if (!html || !title || capacity < 2u) return -1;
    title[0] = '\0';
    while (html[i]) {
        if (html[i] == '<') {
            char tag[HTML_TAG_CAP]; int closing = 0, self = 0;
            int r = read_tag(html, &i, tag, sizeof(tag), &closing, &self);
            if (r == 1 && !closing) {
                struct HtmlNode node; memset(&node, 0, sizeof(node)); parse_tag_fields(&node, tag);
                if (!self && (equal_ci(node.tag, "script") || equal_ci(node.tag, "style"))) skip_raw(html, &i, node.tag);
                else if (equal_ci(node.tag, "title") && !self) {
                    while (html[i] && !(html[i] == '<' && html[i + 1u] == '/')) {
                        char c;
                        if (html[i] == '&') {
                            uint32_t consumed = 0;
                            if (decode_entity(html + i + 1u, &consumed, &c)) { i += consumed + 1u; }
                            else c = html[i++];
                        } else c = html[i++];
                        if (is_space(c)) pending_space = used != 0u;
                        else {
                            if (pending_space && used + 1u < capacity) title[used++] = ' ';
                            pending_space = 0;
                            if (used + 1u < capacity) title[used++] = c;
                        }
                    }
                    while (used && title[used - 1u] == ' ') --used;
                    title[used] = '\0';
                    return used ? 0 : -1;
                }
            }
        } else ++i;
    }
    return -1;
}
