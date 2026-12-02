#include "browser_js.h"
#include <stddef.h>
#include <string.h>

#define JS_VARIABLES 16u
#define JS_NAME_CAP  24u
#define JS_VALUE_CAP 192u
#define JS_ID_CAP 48u
#define JS_MUTATION_CAP 16u

typedef struct {
    char id[JS_ID_CAP];
    char attribute[24];
    char value[JS_VALUE_CAP];
    uint8_t is_html;
    uint8_t is_attribute;
    uint8_t class_operation;
    uint8_t style_property;
} JsMutation;

typedef struct {
    char name[JS_NAME_CAP];
    char value[JS_VALUE_CAP];
} JsVariable;

typedef struct {
    const char *cursor;
    const char *end;
    JsVariable *variables;
    uint32_t *variable_count;
    char *writes;
    uint32_t write_capacity;
    uint32_t write_length;
    char *title;
    uint32_t title_capacity;
    JsMutation *mutations;
    uint32_t *mutation_count;
} JsContext;

static int js_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char js_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static int js_equal_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (js_lower(*a++) != js_lower(*b++)) return 0;
    }
    return *a == '\0' && *b == '\0';
}

static int js_starts_ci(const char *p, const char *end, const char *word)
{
    while (*word) {
        if (p >= end || js_lower(*p++) != js_lower(*word++)) return 0;
    }
    return 1;
}

static void js_skip_space(JsContext *ctx)
{
    while (ctx->cursor < ctx->end) {
        if (js_space(*ctx->cursor)) {
            ++ctx->cursor;
            continue;
        }
        if (ctx->end - ctx->cursor >= 2 && ctx->cursor[0] == '/' && ctx->cursor[1] == '/') {
            ctx->cursor += 2;
            while (ctx->cursor < ctx->end && *ctx->cursor != '\n') ++ctx->cursor;
            continue;
        }
        if (ctx->end - ctx->cursor >= 2 && ctx->cursor[0] == '/' && ctx->cursor[1] == '*') {
            ctx->cursor += 2;
            while (ctx->end - ctx->cursor >= 2 &&
                   !(ctx->cursor[0] == '*' && ctx->cursor[1] == '/')) ++ctx->cursor;
            if (ctx->end - ctx->cursor >= 2) ctx->cursor += 2;
            continue;
        }
        break;
    }
}

static int js_identifier_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

static int js_identifier_char(char c)
{
    return js_identifier_start(c) || (c >= '0' && c <= '9');
}

static int js_read_identifier(JsContext *ctx, char *out, uint32_t capacity)
{
    uint32_t n = 0;
    js_skip_space(ctx);
    if (ctx->cursor >= ctx->end || !js_identifier_start(*ctx->cursor)) return 0;
    while (ctx->cursor < ctx->end && js_identifier_char(*ctx->cursor)) {
        if (n + 1u < capacity) out[n++] = *ctx->cursor;
        ++ctx->cursor;
    }
    if (capacity) out[n] = '\0';
    return 1;
}

static JsVariable *js_find_variable(JsContext *ctx, const char *name, int create)
{
    if (!ctx->variables || !ctx->variable_count) return 0;
    for (uint32_t i = 0; i < *ctx->variable_count; ++i)
        if (strcmp(ctx->variables[i].name, name) == 0) return &ctx->variables[i];
    if (!create || *ctx->variable_count >= JS_VARIABLES) return 0;
    {
        JsVariable *v = &ctx->variables[(*ctx->variable_count)++];
        strncpy(v->name, name, sizeof(v->name) - 1u);
        v->name[sizeof(v->name) - 1u] = '\0';
        v->value[0] = '\0';
        return v;
    }
}

static int js_read_string(JsContext *ctx, char *out, uint32_t capacity)
{
    char quote;
    uint32_t n = 0;
    if (ctx->cursor >= ctx->end || (*ctx->cursor != '\'' && *ctx->cursor != '"')) return 0;
    quote = *ctx->cursor++;
    while (ctx->cursor < ctx->end) {
        char c = *ctx->cursor++;
        if (c == quote) {
            if (capacity) out[n] = '\0';
            return 1;
        }
        if (c == '\\' && ctx->cursor < ctx->end) {
            c = *ctx->cursor++;
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            else if (c != '\\' && c != '\'' && c != '"') {
                /* Unknown escapes are preserved as their escaped character. */
            }
        }
        if (n + 1u < capacity) out[n++] = c;
    }
    return 0;
}

static int js_read_primary(JsContext *ctx, char *out, uint32_t capacity)
{
    char name[JS_NAME_CAP];
    uint32_t n = 0;
    js_skip_space(ctx);
    if (ctx->cursor >= ctx->end) return 0;
    if (*ctx->cursor == '\'' || *ctx->cursor == '"')
        return js_read_string(ctx, out, capacity);
    if (js_read_identifier(ctx, name, sizeof(name))) {
        JsVariable *v = js_find_variable(ctx, name, 0);
        const char *literal = 0;
        if (v) literal = v->value;
        else if (strcmp(name, "true") == 0) literal = "true";
        else if (strcmp(name, "false") == 0) literal = "false";
        else if (strcmp(name, "null") == 0) literal = "null";
        if (!literal) return 0;
        strncpy(out, literal, capacity - 1u);
        out[capacity - 1u] = '\0';
        return 1;
    }
    if ((*ctx->cursor >= '0' && *ctx->cursor <= '9') || *ctx->cursor == '-') {
        while (ctx->cursor < ctx->end) {
            char c = *ctx->cursor;
            if (!((c >= '0' && c <= '9') || c == '.' || c == '-')) break;
            if (n + 1u < capacity) out[n++] = c;
            ++ctx->cursor;
        }
        out[n] = '\0';
        return 1;
    }
    return 0;
}

static int js_read_expression(JsContext *ctx, char *out, uint32_t capacity)
{
    char part[JS_VALUE_CAP];
    uint32_t used = 0;
    if (capacity < 2u || !js_read_primary(ctx, out, capacity)) return 0;
    used = (uint32_t)strlen(out);
    for (;;) {
        js_skip_space(ctx);
        if (ctx->cursor >= ctx->end || *ctx->cursor != '+') break;
        ++ctx->cursor;
        if (!js_read_primary(ctx, part, sizeof(part))) return 0;
        {
            uint32_t n = (uint32_t)strlen(part);
            if (n > capacity - used - 1u) n = capacity - used - 1u;
            memcpy(out + used, part, n);
            used += n;
            out[used] = '\0';
        }
    }
    return 1;
}

static void js_skip_statement(JsContext *ctx)
{
    char quote = 0;
    int depth = 0;
    while (ctx->cursor < ctx->end) {
        char c = *ctx->cursor++;
        if (quote) {
            if (c == '\\' && ctx->cursor < ctx->end) ++ctx->cursor;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') quote = c;
        else if (c == '(' || c == '{' || c == '[') ++depth;
        else if ((c == ')' || c == '}' || c == ']') && depth) --depth;
        else if (c == ';' && !depth) break;
    }
}

static void js_append_write(JsContext *ctx, const char *text)
{
    uint32_t n = (uint32_t)strlen(text);
    if (n > ctx->write_capacity - ctx->write_length - 1u)
        n = ctx->write_capacity - ctx->write_length - 1u;
    if (!n) return;
    memcpy(ctx->writes + ctx->write_length, text, n);
    ctx->write_length += n;
    ctx->writes[ctx->write_length] = '\0';
}

static int js_record_mutation(JsContext *ctx, const char *id,
                              const char *value, int is_html)
{
    JsMutation *mutation;
    if (!ctx->mutations || !ctx->mutation_count ||
        *ctx->mutation_count >= JS_MUTATION_CAP || !id[0]) return -1;
    mutation = &ctx->mutations[(*ctx->mutation_count)++];
    memset(mutation, 0, sizeof(*mutation));
    strncpy(mutation->id, id, sizeof(mutation->id) - 1u);
    mutation->id[sizeof(mutation->id) - 1u] = '\0';
    strncpy(mutation->value, value, sizeof(mutation->value) - 1u);
    mutation->value[sizeof(mutation->value) - 1u] = '\0';
    mutation->is_html = is_html ? 1u : 0u;
    return 0;
}

static int js_attr_id_matches(const char *tag, const char *tag_end, const char *wanted)
{
    const char *p = tag;
    while (p < tag_end && !js_space(*p) && *p != '/') ++p;
    while (p < tag_end) {
        char name[JS_ID_CAP];
        uint32_t n = 0;
        char quote = 0;
        while (p < tag_end && (js_space(*p) || *p == '/')) ++p;
        if (p >= tag_end) break;
        while (p < tag_end && !js_space(*p) && *p != '=' && *p != '/' && *p != '>') {
            if (n + 1u < sizeof(name)) name[n++] = *p;
            ++p;
        }
        name[n] = '\0';
        while (p < tag_end && js_space(*p)) ++p;
        if (p >= tag_end || *p != '=') continue;
        ++p;
        while (p < tag_end && js_space(*p)) ++p;
        if (p < tag_end && (*p == '\'' || *p == '"')) quote = *p++;
        {
            const char *value = p;
            while (p < tag_end && (quote ? *p != quote : !js_space(*p) && *p != '>')) ++p;
            if (js_equal_ci(name, "id") && (uint32_t)(p - value) == strlen(wanted) &&
                memcmp(value, wanted, strlen(wanted)) == 0) return 1;
        }
        if (quote && p < tag_end) ++p;
    }
    return 0;
}

static int js_find_element_content(char *html, const char *wanted_id,
                                   char **content_start, char **content_end)
{
    char *p = html;
    while ((p = strchr(p, '<')) != 0) {
        char *tag_start = p + 1;
        char *tag_end;
        char name[JS_NAME_CAP];
        uint32_t n = 0;
        char quote = 0;
        int self_closing;
        if (*tag_start == '/' || *tag_start == '!' || *tag_start == '?') { ++p; continue; }
        while (tag_start[n] && !js_space(tag_start[n]) && tag_start[n] != '>' &&
               tag_start[n] != '/' && n + 1u < sizeof(name)) {
            name[n] = tag_start[n];
            ++n;
        }
        name[n] = '\0';
        if (!n) { ++p; continue; }
        tag_end = tag_start + n;
        while (*tag_end) {
            if (quote) {
                if (*tag_end == quote) quote = 0;
            } else if (*tag_end == '\'' || *tag_end == '"') quote = *tag_end;
            else if (*tag_end == '>') break;
            ++tag_end;
        }
        if (!*tag_end) return 0;
        self_closing = tag_end > tag_start && tag_end[-1] == '/';
        if (!self_closing && js_attr_id_matches(tag_start, tag_end, wanted_id)) {
            char *scan = tag_end + 1;
            uint32_t nested = 0;
            while ((scan = strchr(scan, '<')) != 0) {
                char *close = scan + 1;
                int closing = *close == '/';
                uint32_t j = 0;
                char inner_name[JS_NAME_CAP];
                char q = 0;
                char *inner_end;
                if (*close == '!' || *close == '?') { ++scan; continue; }
                if (closing) ++close;
                while (close[j] && !js_space(close[j]) && close[j] != '>' &&
                       close[j] != '/' && j + 1u < sizeof(inner_name)) {
                    inner_name[j] = close[j]; ++j;
                }
                inner_name[j] = '\0';
                inner_end = close + j;
                while (*inner_end) {
                    if (q) { if (*inner_end == q) q = 0; }
                    else if (*inner_end == '\'' || *inner_end == '"') q = *inner_end;
                    else if (*inner_end == '>') break;
                    ++inner_end;
                }
                if (!*inner_end) return 0;
                if (js_equal_ci(inner_name, name)) {
                    if (closing) {
                        if (!nested) {
                            *content_start = tag_end + 1;
                            *content_end = scan;
                            return 1;
                        }
                        --nested;
                    } else if (inner_end == close || inner_end[-1] != '/') {
                        ++nested;
                    }
                }
                scan = inner_end + 1;
            }
            return 0;
        }
        p = tag_end + 1;
    }
    return 0;
}

static int js_find_element_open_tag(char *html, const char *wanted_id,
                                    char **tag_start, char **tag_end)
{
    char *p = html;
    while ((p = strchr(p, '<')) != 0) {
        char *start = p + 1;
        char *end;
        char quote = 0;
        if (*start == '/' || *start == '!' || *start == '?') { ++p; continue; }
        end = start;
        while (*end) {
            if (quote) {
                if (*end == quote) quote = 0;
            } else if (*end == '\'' || *end == '"') quote = *end;
            else if (*end == '>') break;
            ++end;
        }
        if (!*end) return 0;
        if (js_attr_id_matches(start, end, wanted_id)) {
            *tag_start = p;
            *tag_end = end;
            return 1;
        }
        p = end + 1;
    }
    return 0;
}

static int js_escape_attribute(const char *value, char *out, uint32_t capacity)
{
    uint32_t used = 0;
    for (uint32_t i = 0; value[i]; ++i) {
        const char *entity = 0;
        if (value[i] == '&') entity = "&amp;";
        else if (value[i] == '"') entity = "&quot;";
        else if (value[i] == '<') entity = "&lt;";
        else if (value[i] == '>') entity = "&gt;";
        if (entity) {
            uint32_t n = (uint32_t)strlen(entity);
            if (n >= capacity - used) return -1;
            memcpy(out + used, entity, n);
            used += n;
        } else {
            if (used + 1u >= capacity) return -1;
            out[used++] = value[i];
        }
    }
    if (used >= capacity) return -1;
    out[used] = '\0';
    return 0;
}

static int js_set_open_tag_attribute(char *html, uint32_t capacity,
                                     char *tag_start, char *tag_end,
                                     const char *wanted_name, const char *value)
{
    char escaped[JS_VALUE_CAP * 6u];
    char *p = tag_start + 1;
    char *value_start = 0, *value_end = 0;
    char quote = 0;
    uint32_t total, old_size, new_size;

    if (!wanted_name[0] || js_escape_attribute(value, escaped, sizeof(escaped)) != 0)
        return -1;
    while (p < tag_end && !js_space(*p) && *p != '/') ++p;
    while (p < tag_end) {
        char name[24];
        uint32_t n = 0;
        while (p < tag_end && (js_space(*p) || *p == '/')) ++p;
        if (p >= tag_end) break;
        while (p < tag_end && !js_space(*p) && *p != '=' && *p != '/' && *p != '>') {
            if (n + 1u < sizeof(name)) name[n++] = *p;
            ++p;
        }
        name[n] = '\0';
        while (p < tag_end && js_space(*p)) ++p;
        if (p >= tag_end || *p != '=') continue;
        ++p;
        while (p < tag_end && js_space(*p)) ++p;
        if (p < tag_end && (*p == '\'' || *p == '"')) {
            quote = *p++;
            value_start = p;
            while (p < tag_end && *p != quote) ++p;
            value_end = p;
            if (p < tag_end) ++p;
        } else {
            quote = 0;
            value_start = p;
            while (p < tag_end && !js_space(*p) && *p != '>') ++p;
            value_end = p;
        }
        if (js_equal_ci(name, wanted_name)) break;
        value_start = value_end = 0;
    }

    total = (uint32_t)strlen(html);
    new_size = (uint32_t)strlen(escaped);
    if (value_start && value_end) {
        old_size = (uint32_t)(value_end - value_start);
        if (quote) {
            if (new_size > old_size && new_size - old_size > capacity - total - 1u)
                return -1;
            memmove(value_start + new_size, value_end,
                    total - (uint32_t)(value_end - html) + 1u);
            memcpy(value_start, escaped, new_size);
        } else {
            if (new_size + 2u > old_size && new_size + 2u - old_size > capacity - total - 1u)
                return -1;
            memmove(value_start + new_size + 2u, value_end,
                    total - (uint32_t)(value_end - html) + 1u);
            value_start[0] = '\"';
            memcpy(value_start + 1u, escaped, new_size);
            value_start[new_size + 1u] = '\"';
        }
        return 0;
    }

    /* Add a missing attribute immediately before the closing '>' (or '/>'). */
    {
        char addition[JS_VALUE_CAP * 6u + 32u];
        char *insert_at = tag_end;
        uint32_t add = 0;
        const char *parts[] = { " ", wanted_name, "=\"", escaped, "\"" };
        for (uint32_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
            uint32_t n = (uint32_t)strlen(parts[i]);
            if (add + n >= sizeof(addition)) return -1;
            memcpy(addition + add, parts[i], n);
            add += n;
        }
        if (insert_at > tag_start && insert_at[-1] == '/') --insert_at;
        if (add > capacity - total - 1u) return -1;
        memmove(insert_at + add, insert_at, total - (uint32_t)(insert_at - html) + 1u);
        memcpy(insert_at, addition, add);
    }
    return 0;
}

static int js_read_open_tag_attribute(const char *tag_start, const char *tag_end,
                                      const char *wanted_name, char *out,
                                      uint32_t capacity)
{
    const char *p = tag_start + 1;
    if (!capacity) return 0;
    out[0] = '\0';
    while (p < tag_end && !js_space(*p) && *p != '/') ++p;
    while (p < tag_end) {
        char name[24];
        uint32_t n = 0;
        char quote = 0;
        while (p < tag_end && (js_space(*p) || *p == '/')) ++p;
        if (p >= tag_end) break;
        while (p < tag_end && !js_space(*p) && *p != '=' && *p != '/' && *p != '>') {
            if (n + 1u < sizeof(name)) name[n++] = *p;
            ++p;
        }
        name[n] = '\0';
        while (p < tag_end && js_space(*p)) ++p;
        if (p >= tag_end || *p != '=') continue;
        ++p;
        while (p < tag_end && js_space(*p)) ++p;
        if (p < tag_end && (*p == '\'' || *p == '"')) quote = *p++;
        {
            const char *value = p;
            while (p < tag_end && (quote ? *p != quote : !js_space(*p) && *p != '>')) ++p;
            if (js_equal_ci(name, wanted_name)) {
                uint32_t length = (uint32_t)(p - value);
                if (length >= capacity) length = capacity - 1u;
                memcpy(out, value, length);
                out[length] = '\0';
                return 1;
            }
        }
        if (quote && p < tag_end) ++p;
    }
    return 0;
}

static int js_class_token_present(const char *classes, const char *token)
{
    const char *p = classes;
    uint32_t token_length = (uint32_t)strlen(token);
    while (*p) {
        const char *start;
        uint32_t length;
        while (js_space(*p)) ++p;
        start = p;
        while (*p && !js_space(*p)) ++p;
        length = (uint32_t)(p - start);
        if (length == token_length && memcmp(start, token, length) == 0) return 1;
    }
    return 0;
}

static int js_update_class_list(const char *classes, const char *token,
                                uint8_t operation, char *out, uint32_t capacity)
{
    uint32_t used = 0;
    int present;
    const char *p = classes;
    if (!token[0] || !capacity) return -1;
    for (uint32_t i = 0; token[i]; ++i) if (js_space(token[i])) return -1;
    present = js_class_token_present(classes, token);
    if (operation == 1u && present) operation = 0u; /* add existing token */
    if (operation == 2u && !present) operation = 0u; /* remove absent token */
    if (operation == 3u) operation = present ? 2u : 1u;

    while (*p) {
        const char *start;
        uint32_t length;
        while (js_space(*p)) ++p;
        if (!*p) break;
        start = p;
        while (*p && !js_space(*p)) ++p;
        length = (uint32_t)(p - start);
        if (operation == 2u && length == strlen(token) &&
            memcmp(start, token, length) == 0) continue;
        if (used && used + 1u < capacity) out[used++] = ' ';
        if (length > capacity - used - 1u) return -1;
        memcpy(out + used, start, length);
        used += length;
    }
    if (operation == 1u) {
        uint32_t length = (uint32_t)strlen(token);
        if (used && used + 1u < capacity) out[used++] = ' ';
        if (length > capacity - used - 1u) return -1;
        memcpy(out + used, token, length);
        used += length;
    }
    out[used] = '\0';
    return 0;
}

static int js_record_class_mutation(JsContext *ctx, const char *id,
                                    const char *token, uint8_t operation)
{
    JsMutation *mutation;
    if (!ctx->mutations || !ctx->mutation_count ||
        *ctx->mutation_count >= JS_MUTATION_CAP || !id[0] || !token[0] ||
        (operation != 1u && operation != 2u && operation != 3u)) return -1;
    for (uint32_t i = 0; token[i]; ++i) if (js_space(token[i])) return -1;
    mutation = &ctx->mutations[(*ctx->mutation_count)++];
    memset(mutation, 0, sizeof(*mutation));
    strncpy(mutation->id, id, sizeof(mutation->id) - 1u);
    strncpy(mutation->attribute, "class", sizeof(mutation->attribute) - 1u);
    strncpy(mutation->value, token, sizeof(mutation->value) - 1u);
    mutation->is_attribute = 1u;
    mutation->class_operation = operation;
    return 0;
}

static int js_attribute_name_allowed(const char *name)
{
    static const char *const allowed[] = {
        "class", "style", "title", "hidden", "alt", "placeholder", "value"
    };
    for (uint32_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)
        if (js_equal_ci(name, allowed[i])) return 1;
    return 0;
}

static int js_style_property_name(const char *member, char *css_name, uint32_t capacity)
{
    static const struct { const char *js_name; const char *css_name; } properties[] = {
        { "color", "color" },
        { "backgroundColor", "background-color" },
        { "display", "display" },
        { "textTransform", "text-transform" },
        { "textDecoration", "text-decoration" },
        { "fontWeight", "font-weight" },
        { "textAlign", "text-align" },
        { "whiteSpace", "white-space" },
        { "marginTop", "margin-top" },
        { "marginBottom", "margin-bottom" },
        { "textIndent", "text-indent" },
        { "listStyleType", "list-style-type" }
    };
    for (uint32_t i = 0; i < sizeof(properties) / sizeof(properties[0]); ++i) {
        if (strcmp(member, properties[i].js_name) == 0) {
            uint32_t n = (uint32_t)strlen(properties[i].css_name);
            if (n >= capacity) return 0;
            memcpy(css_name, properties[i].css_name, n + 1u);
            return 1;
        }
    }
    return 0;
}

static int js_record_style_mutation(JsContext *ctx, const char *id,
                                    const char *property, const char *value)
{
    JsMutation *mutation;
    if (!ctx->mutations || !ctx->mutation_count ||
        *ctx->mutation_count >= JS_MUTATION_CAP || !id[0] || !property[0]) return -1;
    mutation = &ctx->mutations[(*ctx->mutation_count)++];
    memset(mutation, 0, sizeof(*mutation));
    strncpy(mutation->id, id, sizeof(mutation->id) - 1u);
    strncpy(mutation->attribute, property, sizeof(mutation->attribute) - 1u);
    strncpy(mutation->value, value, sizeof(mutation->value) - 1u);
    mutation->is_attribute = 1u;
    mutation->style_property = 1u;
    return 0;
}

static int js_record_attribute_mutation(JsContext *ctx, const char *id,
                                        const char *attribute, const char *value)
{
    JsMutation *mutation;
    if (!ctx->mutations || !ctx->mutation_count ||
        *ctx->mutation_count >= JS_MUTATION_CAP || !id[0] ||
        !js_attribute_name_allowed(attribute)) return -1;
    mutation = &ctx->mutations[(*ctx->mutation_count)++];
    memset(mutation, 0, sizeof(*mutation));
    strncpy(mutation->id, id, sizeof(mutation->id) - 1u);
    strncpy(mutation->attribute, attribute, sizeof(mutation->attribute) - 1u);
    strncpy(mutation->value, value, sizeof(mutation->value) - 1u);
    mutation->is_attribute = 1u;
    return 0;
}

static int js_make_text_content(const char *input, char *out, uint32_t capacity)
{
    uint32_t used = 0;
    for (uint32_t i = 0; input[i]; ++i) {
        const char *entity = 0;
        if (input[i] == '&') entity = "&amp;";
        else if (input[i] == '<') entity = "&lt;";
        else if (input[i] == '>') entity = "&gt;";
        else if (input[i] == '"') entity = "&quot;";
        if (entity) {
            uint32_t n = (uint32_t)strlen(entity);
            if (n >= capacity - used) return -1;
            memcpy(out + used, entity, n);
            used += n;
        } else {
            if (used + 1u >= capacity) return -1;
            out[used++] = input[i];
        }
    }
    out[used] = '\0';
    return 0;
}

static int js_apply_mutations(char *html, uint32_t capacity,
                              JsMutation *mutations, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (mutations[i].is_attribute) {
            char *tag_start, *tag_end;
            if (js_find_element_open_tag(html, mutations[i].id, &tag_start, &tag_end)) {
                if (mutations[i].class_operation) {
                    char current[JS_VALUE_CAP], updated[JS_VALUE_CAP];
                    (void)js_read_open_tag_attribute(tag_start, tag_end, "class",
                                                     current, sizeof(current));
                    if (js_update_class_list(current, mutations[i].value,
                                             mutations[i].class_operation,
                                             updated, sizeof(updated)) == 0)
                        (void)js_set_open_tag_attribute(html, capacity, tag_start, tag_end,
                                                        "class", updated);
                } else if (mutations[i].style_property) {
                    char current[JS_VALUE_CAP], updated[JS_VALUE_CAP];
                    uint32_t used;
                    (void)js_read_open_tag_attribute(tag_start, tag_end, "style",
                                                     current, sizeof(current));
                    used = (uint32_t)strlen(current);
                    if (used >= sizeof(updated)) used = sizeof(updated) - 1u;
                    if (used) memcpy(updated, current, used);
                    if (used && used + 1u < sizeof(updated)) updated[used++] = ';';
                    if (used && used + 1u < sizeof(updated)) updated[used++] = ' ';
                    updated[used] = '\0';
                    {
                        const char *parts[] = { mutations[i].attribute, ": ", mutations[i].value };
                        int valid = 1;
                        for (uint32_t part = 0; part < sizeof(parts) / sizeof(parts[0]); ++part) {
                            uint32_t n = (uint32_t)strlen(parts[part]);
                            if (n > sizeof(updated) - used - 1u) { valid = 0; break; }
                            memcpy(updated + used, parts[part], n);
                            used += n;
                            updated[used] = '\0';
                        }
                        if (valid)
                            (void)js_set_open_tag_attribute(html, capacity, tag_start, tag_end,
                                                            "style", updated);
                    }
                } else {
                    (void)js_set_open_tag_attribute(html, capacity, tag_start, tag_end,
                                                    mutations[i].attribute, mutations[i].value);
                }
            }
        } else {
            char *begin, *end;
            char escaped[JS_VALUE_CAP * 6u];
            const char *replacement = mutations[i].value;
            uint32_t total, old_size, new_size;
            if (!mutations[i].is_html) {
                if (js_make_text_content(replacement, escaped, sizeof(escaped)) != 0) continue;
                replacement = escaped;
            }
            if (!js_find_element_content(html, mutations[i].id, &begin, &end)) continue;
            total = (uint32_t)strlen(html);
            old_size = (uint32_t)(end - begin);
            new_size = (uint32_t)strlen(replacement);
            if (new_size > old_size && new_size - old_size > capacity - total - 1u) continue;
            memmove(begin + new_size, end, total - (uint32_t)(end - html) + 1u);
            memcpy(begin, replacement, new_size);
        }
    }
    return 0;
}

static void js_execute_script(const char *source, uint32_t length,
                              char *writes, uint32_t write_capacity,
                              char *title, uint32_t title_capacity,
                              JsMutation *mutations, uint32_t *mutation_count,
                              JsVariable *variables, uint32_t *variable_count)
{
    JsContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.cursor = source;
    ctx.end = source + length;
    ctx.writes = writes;
    ctx.write_capacity = write_capacity;
    ctx.title = title;
    ctx.title_capacity = title_capacity;
    ctx.mutations = mutations;
    ctx.mutation_count = mutation_count;
    ctx.variables = variables;
    ctx.variable_count = variable_count;
    if (write_capacity) writes[0] = '\0';

    while (ctx.cursor < ctx.end) {
        char first[JS_NAME_CAP], second[JS_NAME_CAP], value[JS_VALUE_CAP];
        js_skip_space(&ctx);
        if (ctx.cursor >= ctx.end) break;
        if (*ctx.cursor == ';') { ++ctx.cursor; continue; }

        if (js_read_identifier(&ctx, first, sizeof(first))) {
            if ((strcmp(first, "var") == 0 || strcmp(first, "let") == 0 ||
                 strcmp(first, "const") == 0)) {
                if (!js_read_identifier(&ctx, second, sizeof(second))) {
                    js_skip_statement(&ctx);
                    continue;
                }
                js_skip_space(&ctx);
                if (ctx.cursor < ctx.end && *ctx.cursor == '=') {
                    JsVariable *v;
                    ++ctx.cursor;
                    if (js_read_expression(&ctx, value, sizeof(value)) &&
                        (v = js_find_variable(&ctx, second, 1)) != 0) {
                        strncpy(v->value, value, sizeof(v->value) - 1u);
                        v->value[sizeof(v->value) - 1u] = '\0';
                    }
                }
                js_skip_statement(&ctx);
                continue;
            }
            if (strcmp(first, "document") == 0) {
                char member[JS_NAME_CAP];
                js_skip_space(&ctx);
                if (ctx.cursor < ctx.end && *ctx.cursor == '.') {
                    ++ctx.cursor;
                    if (!js_read_identifier(&ctx, member, sizeof(member))) {
                        js_skip_statement(&ctx);
                        continue;
                    }
                    js_skip_space(&ctx);
                    if ((strcmp(member, "getElementById") == 0 ||
                         strcmp(member, "querySelector") == 0) &&
                        ctx.cursor < ctx.end && *ctx.cursor == '(') {
                        char target_id[JS_ID_CAP], property[JS_NAME_CAP];
                        int is_query_selector = strcmp(member, "querySelector") == 0;
                        ++ctx.cursor;
                        if (js_read_expression(&ctx, target_id, sizeof(target_id))) {
                            if (is_query_selector) {
                                uint32_t selector_length = (uint32_t)strlen(target_id);
                                /* This bounded bootstrap currently resolves only #id selectors. */
                                if (selector_length < 2u || target_id[0] != '#' ||
                                    selector_length >= sizeof(target_id)) {
                                    js_skip_statement(&ctx);
                                    continue;
                                }
                                memmove(target_id, target_id + 1u, selector_length);
                            }
                            js_skip_space(&ctx);
                            if (ctx.cursor < ctx.end && *ctx.cursor == ')') ++ctx.cursor;
                            js_skip_space(&ctx);
                            if (ctx.cursor < ctx.end && *ctx.cursor == '.') {
                                ++ctx.cursor;
                                if (js_read_identifier(&ctx, property, sizeof(property))) {
                                    js_skip_space(&ctx);
                                    if (ctx.cursor < ctx.end && *ctx.cursor == '=') {
                                        ++ctx.cursor;
                                        if ((strcmp(property, "innerHTML") == 0 ||
                                             strcmp(property, "textContent") == 0 ||
                                             strcmp(property, "innerText") == 0) &&
                                            js_read_expression(&ctx, value, sizeof(value)))
                                            (void)js_record_mutation(&ctx, target_id, value,
                                                strcmp(property, "innerHTML") == 0);
                                        else if (strcmp(property, "className") == 0 &&
                                                 js_read_expression(&ctx, value, sizeof(value)))
                                            (void)js_record_attribute_mutation(&ctx, target_id, "class", value);
                                    } else if (strcmp(property, "classList") == 0 &&
                                               ctx.cursor < ctx.end && *ctx.cursor == '.') {
                                        char operation_name[JS_NAME_CAP], token[JS_VALUE_CAP];
                                        uint8_t operation = 0u;
                                        ++ctx.cursor;
                                        if (js_read_identifier(&ctx, operation_name, sizeof(operation_name)) &&
                                            ctx.cursor < ctx.end && *ctx.cursor == '(') {
                                            ++ctx.cursor;
                                            if (js_read_expression(&ctx, token, sizeof(token))) {
                                                js_skip_space(&ctx);
                                                if (ctx.cursor < ctx.end && *ctx.cursor == ')') ++ctx.cursor;
                                                if (strcmp(operation_name, "add") == 0) operation = 1u;
                                                else if (strcmp(operation_name, "remove") == 0) operation = 2u;
                                                else if (strcmp(operation_name, "toggle") == 0) operation = 3u;
                                                if (operation)
                                                    (void)js_record_class_mutation(&ctx, target_id, token, operation);
                                            }
                                        }
                                    } else if (strcmp(property, "style") == 0 &&
                                               ctx.cursor < ctx.end && *ctx.cursor == '.') {
                                        char style_member[JS_NAME_CAP], css_property[24];
                                        ++ctx.cursor;
                                        if (js_read_identifier(&ctx, style_member, sizeof(style_member)) &&
                                            js_style_property_name(style_member, css_property, sizeof(css_property))) {
                                            js_skip_space(&ctx);
                                            if (ctx.cursor < ctx.end && *ctx.cursor == '=') {
                                                ++ctx.cursor;
                                                if (js_read_expression(&ctx, value, sizeof(value)))
                                                    (void)js_record_style_mutation(&ctx, target_id,
                                                                                   css_property, value);
                                            }
                                        }
                                    } else if (strcmp(property, "setAttribute") == 0 &&
                                               ctx.cursor < ctx.end && *ctx.cursor == '(') {
                                        char attribute[24], attr_value[JS_VALUE_CAP];
                                        ++ctx.cursor;
                                        if (js_read_expression(&ctx, attribute, sizeof(attribute))) {
                                            js_skip_space(&ctx);
                                            if (ctx.cursor < ctx.end && *ctx.cursor == ',') {
                                                ++ctx.cursor;
                                                if (js_read_expression(&ctx, attr_value, sizeof(attr_value))) {
                                                    js_skip_space(&ctx);
                                                    if (ctx.cursor < ctx.end && *ctx.cursor == ')') ++ctx.cursor;
                                                    (void)js_record_attribute_mutation(&ctx, target_id,
                                                                                      attribute, attr_value);
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        js_skip_statement(&ctx);
                        continue;
                    }
                    if (strcmp(member, "write") == 0 && ctx.cursor < ctx.end && *ctx.cursor == '(') {
                        ++ctx.cursor;
                        if (js_read_expression(&ctx, value, sizeof(value)))
                            js_append_write(&ctx, value);
                        js_skip_space(&ctx);
                        if (ctx.cursor < ctx.end && *ctx.cursor == ')') ++ctx.cursor;
                        js_skip_statement(&ctx);
                        continue;
                    }
                    if (strcmp(member, "title") == 0 && ctx.cursor < ctx.end && *ctx.cursor == '=') {
                        ++ctx.cursor;
                        if (js_read_expression(&ctx, value, sizeof(value)) && title_capacity) {
                            strncpy(title, value, title_capacity - 1u);
                            title[title_capacity - 1u] = '\0';
                        }
                        js_skip_statement(&ctx);
                        continue;
                    }
                }
            }
        }
        js_skip_statement(&ctx);
    }
}

static const char *js_find_tag_end(const char *tag_start)
{
    char quote = 0;
    const char *p = tag_start;
    while (*p) {
        if (quote) {
            if (*p == quote) quote = 0;
        } else if (*p == '\'' || *p == '"') {
            quote = *p;
        } else if (*p == '>') {
            return p;
        }
        ++p;
    }
    return 0;
}

static int js_tag_attribute(const char *tag, const char *tag_end,
                            const char *wanted, char *out, uint32_t capacity)
{
    const char *p = tag;
    if (!tag || !tag_end || !wanted || !out || capacity < 2u) return 0;
    out[0] = '\0';
    while (p < tag_end && !js_space(*p) && *p != '/') ++p;
    while (p < tag_end) {
        char name[JS_NAME_CAP];
        uint32_t n = 0;
        char quote = 0;
        while (p < tag_end && (js_space(*p) || *p == '/')) ++p;
        if (p >= tag_end) break;
        while (p < tag_end && !js_space(*p) && *p != '=' && *p != '/' && *p != '>') {
            if (n + 1u < sizeof(name)) name[n++] = *p;
            ++p;
        }
        name[n] = '\0';
        while (p < tag_end && js_space(*p)) ++p;
        if (p >= tag_end || *p != '=') continue;
        ++p;
        while (p < tag_end && js_space(*p)) ++p;
        if (p < tag_end && (*p == '\'' || *p == '"')) quote = *p++;
        {
            const char *value = p;
            uint32_t copied = 0;
            while (p < tag_end && (quote ? *p != quote : !js_space(*p) && *p != '>')) ++p;
            if (js_equal_ci(name, wanted)) {
                while (value < p && copied + 1u < capacity) out[copied++] = *value++;
                out[copied] = '\0';
                return 1;
            }
        }
        if (quote && p < tag_end) ++p;
    }
    return 0;
}

static int js_classic_script_type(const char *type)
{
    char normalized[48];
    uint32_t n = 0;
    if (!type || !type[0]) return 1;
    while (type[n] && type[n] != ';' && n + 1u < sizeof(normalized)) {
        normalized[n] = js_lower(type[n]);
        ++n;
    }
    normalized[n] = '\0';
    while (n && js_space(normalized[n - 1u])) normalized[--n] = '\0';
    {
        uint32_t start = 0;
        while (normalized[start] && js_space(normalized[start])) ++start;
        if (start) memmove(normalized, normalized + start, n - start + 1u);
    }
    return !normalized[0] || js_equal_ci(normalized, "text/javascript") ||
           js_equal_ci(normalized, "application/javascript") ||
           js_equal_ci(normalized, "text/ecmascript") ||
           js_equal_ci(normalized, "application/ecmascript") ||
           js_equal_ci(normalized, "application/x-javascript");
}

static const BrowserJsExternalScript *js_find_external_script(
    const BrowserJsExternalScript *scripts, uint32_t script_count, const char *url)
{
    if (!scripts || !url || !url[0]) return 0;
    for (uint32_t i = 0; i < script_count; ++i)
        if (scripts[i].url[0] && strcmp(scripts[i].url, url) == 0 &&
            scripts[i].length <= BROWSER_JS_EXTERNAL_SOURCE_CAP)
            return &scripts[i];
    return 0;
}

static const char *js_find_script_end(const char *p)
{
    while (*p) {
        if (p[0] == '<' && p[1] == '/') {
            const char *q = p + 2;
            if (js_starts_ci(q, q + strlen(q), "script")) {
                q += 6;
                while (*q && js_space(*q)) ++q;
                if (*q == '>') return p;
            }
        }
        ++p;
    }
    return 0;
}

static int js_append_bytes(char *out, uint32_t capacity, uint32_t *used,
                           const char *data, uint32_t length)
{
    if (length > capacity - *used - 1u) return -1;
    memcpy(out + *used, data, length);
    *used += length;
    out[*used] = '\0';
    return 0;
}

int browser_js_process_html_with_external(
    const char *input, char *output, uint32_t capacity,
    char *title_override, uint32_t title_capacity,
    uint32_t *executed_scripts,
    const BrowserJsExternalScript *external_scripts,
    uint32_t external_script_count)
{
    const char *p;
    JsMutation mutations[JS_MUTATION_CAP];
    JsVariable variables[JS_VARIABLES];
    uint32_t variable_count = 0;
    uint32_t mutation_count = 0;
    uint32_t used = 0, scripts = 0;
    if (!input || !output || capacity < 2u) return -1;
    output[0] = '\0';
    memset(variables, 0, sizeof(variables));
    if (title_override && title_capacity) title_override[0] = '\0';
    if (executed_scripts) *executed_scripts = 0;

    p = input;
    while (*p) {
        const char *tag_end;
        const char *script_start;
        const char *script_end;
        const char *close_end;
        char generated[4096];
        char external_url[BROWSER_JS_EXTERNAL_URL_CAP];
        char script_type[48];
        if (p[0] == '<' && strlen(p) >= 7u &&
            js_starts_ci(p + 1, p + 1 + strlen(p + 1), "script") &&
            (js_space(p[7]) || p[7] == '>' || p[7] == '/')) {
            tag_end = js_find_tag_end(p + 1);
            if (!tag_end) return -1;
            external_url[0] = '\0';
            script_type[0] = '\0';
            (void)js_tag_attribute(p + 1, tag_end, "src", external_url, sizeof(external_url));
            (void)js_tag_attribute(p + 1, tag_end, "type", script_type, sizeof(script_type));
            if (js_append_bytes(output, capacity, &used, p,
                                (uint32_t)(tag_end + 1 - p)) != 0) return -1;
            script_start = tag_end + 1;
            script_end = js_find_script_end(script_start);
            if (!script_end) return -1;
            close_end = strchr(script_end, '>');
            if (!close_end) return -1;
            ++close_end;
            if (js_classic_script_type(script_type)) {
                if (external_url[0]) {
                    const BrowserJsExternalScript *external = js_find_external_script(
                        external_scripts, external_script_count, external_url);
                    if (external)
                        js_execute_script(external->source, external->length,
                                          generated, sizeof(generated), title_override, title_capacity,
                                          mutations, &mutation_count, variables, &variable_count);
                    else generated[0] = '\0';
                } else {
                    js_execute_script(script_start, (uint32_t)(script_end - script_start),
                                      generated, sizeof(generated), title_override, title_capacity,
                                      mutations, &mutation_count, variables, &variable_count);
                }
                ++scripts;
            } else {
                generated[0] = '\0';
            }
            if (js_append_bytes(output, capacity, &used, script_start,
                                (uint32_t)(script_end - script_start)) != 0 ||
                js_append_bytes(output, capacity, &used, script_end,
                                (uint32_t)(close_end - script_end)) != 0 ||
                js_append_bytes(output, capacity, &used, generated,
                                (uint32_t)strlen(generated)) != 0)
                return -1;
            p = close_end;
            continue;
        }
        if (js_append_bytes(output, capacity, &used, p, 1u) != 0) return -1;
        ++p;
    }
    if (js_apply_mutations(output, capacity, mutations, mutation_count) != 0) return -1;
    if (executed_scripts) *executed_scripts = scripts;
    return 0;
}

int browser_js_process_html(const char *input, char *output, uint32_t capacity,
                            char *title_override, uint32_t title_capacity,
                            uint32_t *executed_scripts)
{
    return browser_js_process_html_with_external(input, output, capacity,
                                                 title_override, title_capacity,
                                                 executed_scripts, 0, 0u);
}
