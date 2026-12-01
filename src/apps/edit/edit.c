#include "edit.h"
#include <stdint.h>
#include <string.h>
#include "../../include/desktop.h"
#include "../../include/gfx.h"
#include "../../include/keyboard.h"
#include "../../include/ipsfs.h"

#define EDIT_BUFFER_SIZE (64u * 1024u)
#define EDIT_PATH_SIZE  256
#define EDIT_LINE_HEIGHT 16
#define EDIT_GUTTER      48
#define EDIT_TOPBAR      24
#define EDIT_STATUSBAR   20

#define C_BG       GFX_RGB(20, 23, 30)
#define C_TOP      GFX_RGB(29, 34, 44)
#define C_STATUS   GFX_RGB(35, 42, 54)
#define C_TEXT     GFX_RGB(210, 216, 226)
#define C_MUTED    GFX_RGB(105, 117, 135)
#define C_GUTTER   GFX_RGB(26, 30, 39)
#define C_LINE     GFX_RGB(31, 37, 48)
#define C_CURSOR   GFX_RGB(245, 190, 90)
#define C_KEYWORD  GFX_RGB(198, 120, 221)
#define C_STRING  GFX_RGB(152, 195, 121)
#define C_COMMENT GFX_RGB(106, 130, 112)
#define C_NUMBER  GFX_RGB(209, 154, 102)
#define C_TYPE    GFX_RGB(86, 182, 194)
#define C_FUNCTION GFX_RGB(97, 175, 239)
#define C_PREPROC  GFX_RGB(224, 192, 128)
#define C_MACRO    GFX_RGB(229, 192, 123)
#define C_POPUP    GFX_RGB(24, 29, 39)
#define C_POPUP_SEL GFX_RGB(48, 65, 88)
#define C_POPUP_BORDER GFX_RGB(82, 105, 139)
#define C_WHITE    GFX_RGB(238, 242, 248)
#define EDIT_COMPLETION_MAX 6
#define EDIT_COMPLETION_NAME 40
#define EDIT_COMPLETION_HINT 64

static char editor_buf[EDIT_BUFFER_SIZE];
static char editor_path[EDIT_PATH_SIZE];
static uint32_t editor_len, editor_cursor, editor_scroll;
static int editor_dirty, editor_overwrite, editor_confirm_close, editor_help;
static int editor_saved_ok;
static Window_t *editor_window;
static void editor_ensure_cursor_visible(void);

typedef struct EditorCompletion {
    const char *name;
    const char *hint;
    int is_function;
} EditorCompletion;

typedef struct EditorCompletionMatch {
    char name[EDIT_COMPLETION_NAME];
    char hint[EDIT_COMPLETION_HINT];
    int is_function;
} EditorCompletionMatch;

static EditorCompletionMatch editor_matches[EDIT_COMPLETION_MAX];
static int editor_match_count;
static int editor_match_selected;
static uint32_t editor_match_start, editor_match_end;
static char editor_match_prefix[EDIT_COMPLETION_NAME];
static int editor_completion_dismissed;

static uint32_t line_start(const char *s, uint32_t p) {
    while (p && s[p - 1] != '\n') --p;
    return p;
}
static uint32_t line_end(const char *s, uint32_t p, uint32_t n) {
    while (p < n && s[p] != '\n') ++p;
    return p;
}
static uint32_t line_number_at(uint32_t p) {
    uint32_t line = 1;
    for (uint32_t i = 0; i < p && i < editor_len; ++i)
        if (editor_buf[i] == '\n') ++line;
    return line;
}
static uint32_t line_start_by_number(uint32_t wanted) {
    uint32_t line = 1;
    for (uint32_t i = 0; i < editor_len; ++i) {
        if (line == wanted) return i;
        if (editor_buf[i] == '\n') ++line;
    }
    return editor_len;
}
static uint32_t column_at(uint32_t p) {
    uint32_t start = line_start(editor_buf, p), col = 0;
    for (uint32_t i = start; i < p; ++i)
        col += editor_buf[i] == '\t' ? 4u - (col & 3u) : 1u;
    return col;
}
static uint32_t move_vertical(uint32_t p, int direction) {
    uint32_t col = column_at(p), start = line_start(editor_buf, p);
    uint32_t target_start, target_end, target;
    if (direction < 0) {
        if (!start) return p;
        target_end = start - 1;
        target_start = line_start(editor_buf, target_end);
    } else {
        uint32_t end = line_end(editor_buf, p, editor_len);
        if (end >= editor_len) return p;
        target_start = end + 1;
        target_end = line_end(editor_buf, target_start, editor_len);
    }
    target = target_start;
    while (target < target_end && col) {
        col -= editor_buf[target] == '\t' ? 4u - (col & 3u) : 1u;
        if (col == 0) break;
        ++target;
    }
    if (target > target_end) target = target_end;
    return target;
}
static int is_word_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
static int word_is(const char *s, uint32_t n, const char *word) {
    uint32_t i = 0;
    while (word[i] && i < n && s[i] == word[i]) ++i;
    return word[i] == 0 && i == n;
}
static uint32_t word_color(const char *s, uint32_t n, int followed_by_call) {
    static const char *keywords[] = {
        "if","else","for","while","do","switch","case","default",
        "break","continue","return","goto","sizeof","typedef",
        "static","extern","const","volatile","inline","struct",
        "union","enum","void","char","short","int","long",
        "float","double","signed","unsigned","auto","register",
        "restrict","_Bool","_Atomic","NULL","true","false"
    };
    static const char *types[] = {
        "uint8_t","uint16_t","uint32_t","uint64_t","int8_t",
        "int16_t","int32_t","int64_t","size_t","ssize_t",
        "uintptr_t","intptr_t","FILE","bool","Window_t",
        "Task_t","GfxImage"
    };
    uint32_t i;
    int all_upper = 1;
    for (i = 0; i < sizeof(keywords)/sizeof(keywords[0]); ++i)
        if (word_is(s, n, keywords[i])) return C_KEYWORD;
    for (i = 0; i < sizeof(types)/sizeof(types[0]); ++i)
        if (word_is(s, n, types[i])) return C_TYPE;
    for (i = 0; i < n; ++i) {
        if (s[i] >= 'a' && s[i] <= 'z') { all_upper = 0; break; }
    }
    if (all_upper && n > 1) return C_MACRO;
    if (followed_by_call) return C_FUNCTION;
    return C_TEXT;
}

static const EditorCompletion editor_completion_catalog[] = {
    {"alignof", "C keyword", 0}, {"auto", "C storage class", 0},
    {"define", "preprocessor directive", 0}, {"elif", "preprocessor directive", 0},
    {"endif", "preprocessor directive", 0}, {"error", "preprocessor directive", 0},
    {"ifdef", "preprocessor directive", 0}, {"ifndef", "preprocessor directive", 0},
    {"include", "preprocessor directive", 0}, {"line", "preprocessor directive", 0},
    {"pragma", "preprocessor directive", 0}, {"undef", "preprocessor directive", 0},
    {"break", "C keyword", 0}, {"case", "C keyword", 0},
    {"char", "integer type", 0}, {"const", "type qualifier", 0},
    {"continue", "C keyword", 0}, {"default", "C keyword", 0},
    {"do", "C keyword", 0}, {"double", "floating type", 0},
    {"else", "C keyword", 0}, {"enum", "C type", 0},
    {"extern", "storage class", 0}, {"float", "floating type", 0},
    {"for", "C keyword", 0}, {"goto", "C keyword", 0},
    {"if", "C keyword", 0}, {"inline", "C keyword", 0},
    {"int", "integer type", 0}, {"long", "integer type", 0},
    {"register", "storage class", 0}, {"restrict", "type qualifier", 0},
    {"return", "C keyword", 0}, {"short", "integer type", 0},
    {"signed", "integer type", 0}, {"sizeof", "C operator", 0},
    {"static", "storage class", 0}, {"struct", "C type", 0},
    {"switch", "C keyword", 0}, {"typedef", "C keyword", 0},
    {"union", "C type", 0}, {"unsigned", "integer type", 0},
    {"void", "no return value", 0}, {"volatile", "type qualifier", 0},
    {"while", "C keyword", 0},

    {"bool", "stdbool.h", 0}, {"size_t", "stddef.h", 0},
    {"ssize_t", "sys/types.h", 0}, {"uintptr_t", "stdint.h", 0},
    {"intptr_t", "stdint.h", 0}, {"uint8_t", "stdint.h", 0},
    {"uint16_t", "stdint.h", 0}, {"uint32_t", "stdint.h", 0},
    {"uint64_t", "stdint.h", 0}, {"int8_t", "stdint.h", 0},
    {"int16_t", "stdint.h", 0}, {"int32_t", "stdint.h", 0},
    {"int64_t", "stdint.h", 0}, {"uint_fast8_t", "stdint.h", 0},
    {"uint_fast16_t", "stdint.h", 0}, {"uint_fast32_t", "stdint.h", 0},
    {"uint_fast64_t", "stdint.h", 0}, {"intmax_t", "stdint.h", 0},
    {"uintmax_t", "stdint.h", 0}, {"off_t", "sys/types.h", 0},
    {"FILE", "stdio.h", 0}, {"Window_t", "desktop.h", 0},
    {"task_entry_t", "task.h", 0},

    {"EOF", "stdio.h macro", 0}, {"NULL", "stddef.h macro", 0},
    {"stdin", "stdio.h stream", 0}, {"stdout", "stdio.h stream", 0},
    {"stderr", "stdio.h stream", 0}, {"SEEK_SET", "stdio.h macro", 0},
    {"SEEK_CUR", "stdio.h macro", 0}, {"SEEK_END", "stdio.h macro", 0},
    {"O_RDONLY", "fcntl.h macro", 0}, {"O_WRONLY", "fcntl.h macro", 0},
    {"O_RDWR", "fcntl.h macro", 0}, {"O_CREAT", "fcntl.h macro", 0},
    {"O_TRUNC", "fcntl.h macro", 0}, {"O_APPEND", "fcntl.h macro", 0},

    {"assert", "assert.h macro", 1}, {"atoi", "int atoi(const char *)", 1},
    {"calloc", "void *calloc(size_t, size_t)", 1},
    {"clearerr", "void clearerr(FILE *)", 1},
    {"fclose", "int fclose(FILE *)", 1},
    {"fdopen", "FILE *fdopen(int, const char *)", 1},
    {"feof", "int feof(FILE *)", 1},
    {"ferror", "int ferror(FILE *)", 1},
    {"fgetc", "int fgetc(FILE *)", 1},
    {"getc", "int getc(FILE *)", 1},
    {"fgets", "char *fgets(char *, int, FILE *)", 1},
    {"fileno", "int fileno(FILE *)", 1},
    {"fopen", "FILE *fopen(const char *, const char *)", 1},
    {"fprintf", "int fprintf(FILE *, const char *, ...)", 1},
    {"fputc", "int fputc(int, FILE *)", 1},
    {"fputs", "int fputs(const char *, FILE *)", 1},
    {"fread", "size_t fread(void *, size_t, size_t, FILE *)", 1},
    {"free", "void free(void *)", 1},
    {"fseek", "int fseek(FILE *, long, int)", 1},
    {"ftell", "long ftell(FILE *)", 1},
    {"fwrite", "size_t fwrite(const void *, size_t, size_t, FILE *)", 1},
    {"getcwd", "char *getcwd(char *, size_t)", 1},
    {"getchar", "int getchar(void)", 1},
    {"malloc", "void *malloc(size_t)", 1},
    {"memcmp", "int memcmp(const void *, const void *, size_t)", 1},
    {"memchr", "void *memchr(const void *, int, size_t)", 1},
    {"memcpy", "void *memcpy(void *, const void *, size_t)", 1},
    {"memmove", "void *memmove(void *, const void *, size_t)", 1},
    {"memset", "void *memset(void *, int, size_t)", 1},
    {"printf", "int printf(const char *, ...)", 1},
    {"putchar", "int putchar(int)", 1},
    {"puts", "int puts(const char *)", 1},
    {"perror", "void perror(const char *)", 1},
    {"qsort", "void qsort(void *, size_t, size_t, cmp)", 1},
    {"realloc", "void *realloc(void *, size_t)", 1},
    {"realpath", "char *realpath(const char *, char *)", 1},
    {"remove", "int remove(const char *)", 1},
    {"rename", "int rename(const char *, const char *)", 1},
    {"rewind", "void rewind(FILE *)", 1},
    {"snprintf", "int snprintf(char *, size_t, const char *, ...)", 1},
    {"sprintf", "int sprintf(char *, const char *, ...)", 1},
    {"strcmp", "int strcmp(const char *, const char *)", 1},
    {"strcpy", "char *strcpy(char *, const char *)", 1},
    {"strdup", "char *strdup(const char *)", 1},
    {"strerror", "char *strerror(int)", 1},
    {"strchr", "char *strchr(const char *, int)", 1},
    {"strrchr", "char *strrchr(const char *, int)", 1},
    {"strcspn", "size_t strcspn(const char *, const char *)", 1},
    {"strspn", "size_t strspn(const char *, const char *)", 1},
    {"strpbrk", "char *strpbrk(const char *, const char *)", 1},
    {"strlen", "size_t strlen(const char *)", 1},
    {"strncmp", "int strncmp(const char *, const char *, size_t)", 1},
    {"strncpy", "char *strncpy(char *, const char *, size_t)", 1},
    {"strnlen", "size_t strnlen(const char *, size_t)", 1},
    {"strncasecmp", "int strncasecmp(const char *, const char *, size_t)", 1},
    {"strcasecmp", "int strcasecmp(const char *, const char *)", 1},
    {"strstr", "char *strstr(const char *, const char *)", 1},
    {"strtok", "char *strtok(char *, const char *)", 1},
    {"strtol", "long strtol(const char *, char **, int)", 1},
    {"strtoul", "unsigned long strtoul(const char *, char **, int)", 1},
    {"ungetc", "int ungetc(int, FILE *)", 1},
    {"vfprintf", "int vfprintf(FILE *, const char *, va_list)", 1},
    {"vprintf", "int vprintf(const char *, va_list)", 1},

    {"access", "int access(const char *, int)", 1},
    {"chdir", "int chdir(const char *)", 1},
    {"close", "int close(int fd)", 1},
    {"exec_elf", "int exec_elf(const char *, const char *)", 1},
    {"get_key", "int get_key(void) - non-blocking", 1},
    {"gfx_draw_char", "void gfx_draw_char(int, int, char, uint32_t)", 1},
    {"gfx_draw_rect", "void gfx_draw_rect(int, int, int, int, uint32_t)", 1},
    {"gfx_draw_text", "void gfx_draw_text(int, int, const char *, uint32_t)", 1},
    {"gfx_height", "uint32_t gfx_height(void)", 1},
    {"gfx_present", "int gfx_present(void)", 1},
    {"gfx_width", "uint32_t gfx_width(void)", 1},
    {"input", "char *input(void) - line input", 1},
    {"ips_create_file", "int ips_create_file(const char *)", 1},
    {"ips_delete", "int ips_delete(const char *)", 1},
    {"ips_list", "int ips_list(const char *, char *, int)", 1},
    {"ips_mkdir", "int ips_mkdir(const char *)", 1},
    {"ips_read_file", "int ips_read_file(path, buf, cap, size)", 1},
    {"ips_stat_path", "int ips_stat_path(path, type, size)", 1},
    {"ips_write_file", "int ips_write_file(path, data, size)", 1},
    {"isatty", "int isatty(int fd)", 1},
    {"lseek", "off_t lseek(int, off_t, int)", 1},
    {"open", "int open(const char *, int flags)", 1},
    {"read", "ssize_t read(int, void *, size_t)", 1},
    {"readKey", "char readKey(void) - non-blocking", 1},
    {"sleep", "unsigned int sleep(unsigned int seconds)", 1},
    {"task_create", "uint32_t task_create(task_entry_t, void *)", 1},
    {"task_sleep", "void task_sleep(uint32_t ms)", 1},
    {"task_yield", "void task_yield(void)", 1},
    {"unlink", "int unlink(const char *)", 1},
    {"usleep", "int usleep(unsigned int microseconds)", 1},
    {"term_clear", "void term_clear(void)", 1},
    {"term_print", "void term_print(const char *)", 1},
    {"term_print_char", "void term_print_char(char)", 1},
    {"term_print_cl", "void term_print_cl(const char *, uint32_t)", 1},
    {"wm_create", "Window_t *wm_create(x, y, w, h, title, visible)", 1},
    {"wm_destroy", "void wm_destroy(Window_t *)", 1},
    {"wm_focus", "void wm_focus(Window_t *)", 1},
    {"wm_minimize", "void wm_minimize(Window_t *)", 1},
    {"wm_resize", "void wm_resize(Window_t *, int, int)", 1}
};

static const char *editor_find_signature(void)
{
    uint32_t p = editor_cursor;
    int depth = 0;
    while (p > 0) {
        char c = editor_buf[--p];
        if (c == ')') ++depth;
        else if (c == '(') {
            uint32_t end, start;
            if (depth) { --depth; continue; }
            end = p;
            while (end > 0 && (editor_buf[end - 1] == ' ' || editor_buf[end - 1] == '\t')) --end;
            start = end;
            while (start > 0 && is_word_char(editor_buf[start - 1])) --start;
            if (start == end) return 0;
            for (uint32_t i = 0; i < sizeof(editor_completion_catalog)/sizeof(editor_completion_catalog[0]); ++i) {
                uint32_t n = end - start;
                if (editor_completion_catalog[i].is_function &&
                    strlen(editor_completion_catalog[i].name) == n &&
                    memcmp(editor_buf + start, editor_completion_catalog[i].name, n) == 0)
                    return editor_completion_catalog[i].hint;
            }
            return 0;
        } else if (c == ';' || c == '{' || c == '}' || c == '\n') {
            return 0;
        }
    }
    return 0;
}

static int editor_prefix_matches(const char *name, const char *prefix, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        if (!name[i] || name[i] != prefix[i]) return 0;
    }
    return 1;
}

static int editor_cursor_in_code(void)
{
    uint32_t i = 0;
    int block = 0, line = 0, string = 0, character = 0, escaped = 0;
    while (i < editor_cursor && i < editor_len) {
        char c = editor_buf[i];
        if (line) {
            if (c == '\n') line = 0;
            ++i;
        } else if (block) {
            if (c == '*' && i + 1 < editor_cursor && editor_buf[i + 1] == '/') {
                block = 0; i += 2;
            } else ++i;
        } else if (string || character) {
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if ((string && c == '"') || (character && c == '\'')) {
                string = 0; character = 0;
            }
            ++i;
        } else if (c == '/' && i + 1 < editor_cursor && editor_buf[i + 1] == '/') {
            line = 1; i += 2;
        } else if (c == '/' && i + 1 < editor_cursor && editor_buf[i + 1] == '*') {
            block = 1; i += 2;
        } else if (c == '"') { string = 1; ++i; }
        else if (c == '\'') { character = 1; ++i; }
        else ++i;
    }
    return !line && !block && !string && !character;
}

static int editor_completion_exists(const char *name)
{
    int i;
    for (i = 0; i < editor_match_count; ++i)
        if (strcmp(editor_matches[i].name, name) == 0) return 1;
    return 0;
}

static void editor_add_completion(const char *name, const char *hint, int is_function)
{
    uint32_t n;
    if (!name || !*name || editor_match_count >= EDIT_COMPLETION_MAX) return;
    if (!editor_prefix_matches(name, editor_match_prefix, (uint32_t)strlen(editor_match_prefix))) return;
    if (editor_completion_exists(name)) return;
    n = (uint32_t)strlen(name);
    if (n >= EDIT_COMPLETION_NAME) return;
    if (n == editor_match_end - editor_match_start &&
        memcmp(editor_buf + editor_match_start, name, n) == 0) return;
    memcpy(editor_matches[editor_match_count].name, name, n + 1u);
    if (hint) {
        uint32_t h = (uint32_t)strlen(hint);
        if (h >= EDIT_COMPLETION_HINT) h = EDIT_COMPLETION_HINT - 1u;
        memcpy(editor_matches[editor_match_count].hint, hint, h);
        editor_matches[editor_match_count].hint[h] = 0;
    } else {
        editor_matches[editor_match_count].hint[0] = 0;
    }
    editor_matches[editor_match_count].is_function = is_function;
    ++editor_match_count;
}

static void editor_refresh_completions(void)
{
    uint32_t p, n, i;
    int in_block = 0, in_string = 0, in_char = 0, escaped = 0;
    editor_match_count = 0;
    editor_match_selected = 0;
    editor_match_prefix[0] = 0;
    editor_match_start = editor_match_end = editor_cursor;
    if (editor_completion_dismissed || editor_cursor > editor_len) return;

    p = editor_cursor;
    while (p && is_word_char(editor_buf[p - 1])) --p;
    editor_match_start = p;
    n = editor_cursor - p;
    if (!n || n >= EDIT_COMPLETION_NAME) return;
    memcpy(editor_match_prefix, editor_buf + p, n);
    editor_match_prefix[n] = 0;
    editor_match_end = editor_cursor;
    while (editor_match_end < editor_len && is_word_char(editor_buf[editor_match_end]))
        ++editor_match_end;
    if (!editor_cursor_in_code()) return;

    /* Symbols already present in this translation unit are offered first.
       Ignore comments and string/character literals while scanning. */
    for (i = 0; i < editor_len && editor_match_count < EDIT_COMPLETION_MAX;) {
        char c = editor_buf[i];
        if (in_block) {
            if (c == '*' && i + 1 < editor_len && editor_buf[i + 1] == '/') {
                in_block = 0; i += 2;
            } else ++i;
            continue;
        }
        if (in_string || in_char) {
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if ((in_string && c == '"') || (in_char && c == '\'')) {
                in_string = 0; in_char = 0;
            }
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < editor_len && editor_buf[i + 1] == '/') {
            while (i < editor_len && editor_buf[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1 < editor_len && editor_buf[i + 1] == '*') {
            in_block = 1; i += 2; continue;
        }
        if (c == '"') { in_string = 1; ++i; continue; }
        if (c == '\'') { in_char = 1; ++i; continue; }
        if (is_word_char(c) && !(c >= '0' && c <= '9')) {
            uint32_t j = i + 1, k;
            char token[EDIT_COMPLETION_NAME];
            int is_fn = 0;
            while (j < editor_len && is_word_char(editor_buf[j])) ++j;
            k = j - i;
            if (k < EDIT_COMPLETION_NAME && editor_prefix_matches(editor_buf + i, editor_match_prefix, n)) {
                uint32_t q = j;
                while (q < editor_len && (editor_buf[q] == ' ' || editor_buf[q] == '\t' || editor_buf[q] == '\r' || editor_buf[q] == '\n')) ++q;
                if (q < editor_len && editor_buf[q] == '(') is_fn = 1;
                memcpy(token, editor_buf + i, k); token[k] = 0;
                if (!(i == editor_match_start && j == editor_match_end))
                    editor_add_completion(token, is_fn ? "symbol in this file (function)" : "symbol in this file", is_fn);
            }
            i = j;
            continue;
        }
        ++i;
    }

    for (i = 0; i < sizeof(editor_completion_catalog)/sizeof(editor_completion_catalog[0]) &&
                editor_match_count < EDIT_COMPLETION_MAX; ++i) {
        editor_add_completion(editor_completion_catalog[i].name,
                              editor_completion_catalog[i].hint,
                              editor_completion_catalog[i].is_function);
    }
}

static void editor_accept_completion(void)
{
    EditorCompletionMatch *match;
    uint32_t start, end, old_len, name_len, tail_len, added;
    int add_call;
    uint32_t after_name;
    if (editor_match_count <= 0 || editor_match_selected < 0 ||
        editor_match_selected >= editor_match_count) return;
    match = &editor_matches[editor_match_selected];
    start = editor_match_start;
    end = editor_match_end;
    old_len = editor_len;
    name_len = (uint32_t)strlen(match->name);
    after_name = end;
    while (after_name < editor_len && (editor_buf[after_name] == ' ' ||
           editor_buf[after_name] == '\t' || editor_buf[after_name] == '\r' ||
           editor_buf[after_name] == '\n')) ++after_name;
    add_call = match->is_function && (after_name >= editor_len || editor_buf[after_name] != '(');
    added = name_len + (add_call ? 2u : 0u);
    if (old_len - (end - start) + added >= EDIT_BUFFER_SIZE) return;
    tail_len = old_len - end + 1u;
    memmove(editor_buf + start + added, editor_buf + end, tail_len);
    memcpy(editor_buf + start, match->name, name_len);
    if (add_call) {
        editor_buf[start + name_len] = '(';
        editor_buf[start + name_len + 1u] = ')';
        editor_cursor = start + name_len + 1u;
    } else {
        editor_cursor = start + name_len;
    }
    editor_len = old_len - (end - start) + added;
    editor_dirty = 1;
    editor_completion_dismissed = 0;
    editor_refresh_completions();
}

static int editor_is_directive_line(uint32_t start, uint32_t end)
{
    while (start < end && (editor_buf[start] == ' ' || editor_buf[start] == '\t')) ++start;
    return start < end && editor_buf[start] == '#';
}

static int editor_block_comment_before(uint32_t pos)
{
    uint32_t i = 0;
    int block = 0, string = 0, character = 0, escaped = 0;
    while (i < pos && i < editor_len) {
        char c = editor_buf[i];
        if (block) {
            if (c == '*' && i + 1 < pos && editor_buf[i + 1] == '/') { block = 0; i += 2; }
            else ++i;
        } else if (string || character) {
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if ((string && c == '"') || (character && c == '\'')) { string = 0; character = 0; }
            ++i;
        } else if (c == '/' && i + 1 < pos && editor_buf[i + 1] == '/') {
            while (i < pos && editor_buf[i] != '\n') ++i;
        } else if (c == '/' && i + 1 < pos && editor_buf[i + 1] == '*') {
            block = 1; i += 2;
        } else if (c == '"') { string = 1; ++i; }
        else if (c == '\'') { character = 1; ++i; }
        else ++i;
    }
    return block;
}

static void draw_line_text(int x, int y, uint32_t start, uint32_t end, int *in_block_comment) {
    uint32_t i = start;
    int col = 0, in_string = 0, in_char = 0;
    int directive = editor_is_directive_line(start, end);
    while (i < end) {
        uint32_t color = C_TEXT;
        char c = editor_buf[i];
        if (*in_block_comment) {
            if (c == '*' && i + 1 < end && editor_buf[i + 1] == '/') {
                gfx_draw_char(x + col * 8, y, c, C_COMMENT); ++col; ++i;
                gfx_draw_char(x + col * 8, y, '/', C_COMMENT); ++col; ++i;
                *in_block_comment = 0;
            } else {
                gfx_draw_char(x + col * 8, y, c, C_COMMENT); ++col; ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < end && editor_buf[i + 1] == '/') {
            while (i < end) {
                gfx_draw_char(x + col * 8, y, editor_buf[i++], C_COMMENT);
                ++col;
            }
            return;
        }
        if (c == '/' && i + 1 < end && editor_buf[i + 1] == '*') {
            *in_block_comment = 1;
            gfx_draw_char(x + col * 8, y, '/', C_COMMENT); ++col; ++i;
            gfx_draw_char(x + col * 8, y, '*', C_COMMENT); ++col; ++i;
            continue;
        }
        if (c == '"' && !in_char) { in_string = !in_string; color = C_STRING; }
        else if (c == '\'' && !in_string) { in_char = !in_char; color = C_STRING; }
        else if (in_string || in_char) color = C_STRING;
        else if (directive) color = C_PREPROC;
        else if (c >= '0' && c <= '9') color = C_NUMBER;
        else if (is_word_char(c) && !(c >= '0' && c <= '9')) {
            uint32_t j = i, q;
            while (j < end && is_word_char(editor_buf[j])) ++j;
            q = j;
            while (q < end && (editor_buf[q] == ' ' || editor_buf[q] == '\t')) ++q;
            color = word_color(editor_buf + i, j - i, q < end && editor_buf[q] == '(');
            for (; i < j; ++i) {
                gfx_draw_char(x + col * 8, y, editor_buf[i], color);
                ++col;
            }
            continue;
        }
        if (c == '\t') {
            int spaces = 4 - (col & 3);
            for (int k = 0; k < spaces; ++k) {
                gfx_draw_char(x + col * 8, y, ' ', C_TEXT);
                ++col;
            }
        } else {
            gfx_draw_char(x + col * 8, y, c, color);
            ++col;
        }
        if ((in_string || in_char) && c == '\\' && i + 1 < end) {
            ++i;
            gfx_draw_char(x + col * 8, y, editor_buf[i], C_STRING);
            ++col;
        }
        ++i;
    }
}

static void editor_draw_completions(Window_t *window, int x, int y, int w,
                                    int text_y, int visible_lines,
                                    uint32_t cursor_line, uint32_t cursor_col)
{
    int row, popup_x, popup_y, popup_w, popup_h, content_bottom, i;
    if (editor_match_count <= 0 || editor_match_count > EDIT_COMPLETION_MAX) return;
    if (cursor_line <= editor_scroll) return;
    row = (int)(cursor_line - editor_scroll - 1u);
    if (row < 0 || row >= visible_lines) return;
    popup_w = w - 12;
    if (popup_w > 340) popup_w = 340;
    if (popup_w < 144) return;
    popup_h = 18 + editor_match_count * 16;
    popup_x = x + EDIT_GUTTER + (int)cursor_col * 8;
    if (popup_x + popup_w > x + w - 4) popup_x = x + w - popup_w - 4;
    if (popup_x < x + 4) popup_x = x + 4;
    popup_y = text_y + row * EDIT_LINE_HEIGHT + EDIT_LINE_HEIGHT;
    content_bottom = y + window->h - 2 - EDIT_STATUSBAR;
    if (popup_y + popup_h > content_bottom)
        popup_y = text_y + row * EDIT_LINE_HEIGHT - popup_h;
    if (popup_y < text_y) popup_y = text_y;
    if (popup_y + popup_h > content_bottom) popup_h = content_bottom - popup_y;
    if (popup_h < 20) return;

    gfx_draw_rect(popup_x, popup_y, popup_w, popup_h, C_POPUP);
    gfx_draw_rect_outline(popup_x, popup_y, popup_w, popup_h, C_POPUP_BORDER);
    gfx_draw_text(popup_x + 6, popup_y + 1, "Suggestions", C_MUTED);
    for (i = 0; i < editor_match_count; ++i) {
        int iy = popup_y + 17 + i * 16;
        char label[EDIT_COMPLETION_NAME + 4];
        uint32_t n = (uint32_t)strlen(editor_matches[i].name);
        if (i * 16 + 17 >= popup_h - 1) break;
        memcpy(label, editor_matches[i].name, n);
        if (editor_matches[i].is_function) { label[n++] = '('; label[n++] = ')'; }
        label[n] = 0;
        if (i == editor_match_selected)
            gfx_draw_rect(popup_x + 1, iy, popup_w - 2, 16, C_POPUP_SEL);
        gfx_draw_text(popup_x + 6, iy, label, i == editor_match_selected ? C_WHITE : C_TEXT);
        if (popup_w > 208 && editor_matches[i].hint[0])
            gfx_draw_text(popup_x + 132, iy, editor_matches[i].hint, C_MUTED);
    }
}

static void editor_render(Window_t *window) {
    int x = window->x + 1, y = window->y + 22;
    int w = window->w - 2, h = window->h - 23;
    int text_y, visible_lines;
    uint32_t pos = 0, cursor_line, cursor_col;
    int in_block_comment = 0;
    if (w <= 0 || h <= 0) return;
    editor_ensure_cursor_visible();

    gfx_draw_rect(x, y, w, h, C_BG);
    gfx_draw_rect(x, y, w, EDIT_TOPBAR, C_TOP);
    gfx_draw_text(x + 8, y + 4, "F2 Save   ESC Close   F1 Help", C_MUTED);
    if (editor_dirty) gfx_draw_text(x + w - 72, y + 4, "Modified", C_CURSOR);
    else gfx_draw_text(x + w - 56, y + 4, "Saved", C_STRING);
    gfx_draw_text(x + 190, y + 4, "Tab: complete", editor_match_count ? C_FUNCTION : C_MUTED);

    text_y = y + EDIT_TOPBAR;
    visible_lines = (h - EDIT_TOPBAR - EDIT_STATUSBAR) / EDIT_LINE_HEIGHT;
    if (visible_lines < 1) visible_lines = 1;
    pos = line_start_by_number(editor_scroll + 1);
    in_block_comment = editor_block_comment_before(pos);
    cursor_line = line_number_at(editor_cursor);
    cursor_col = column_at(editor_cursor);

    for (int row = 0; row < visible_lines && pos <= editor_len; ++row) {
        uint32_t end = line_end(editor_buf, pos, editor_len);
        int row_y = text_y + row * EDIT_LINE_HEIGHT;
        int line_no = (int)(editor_scroll + row + 1);
        if (line_no == (int)cursor_line)
            gfx_draw_rect(x, row_y, w, EDIT_LINE_HEIGHT, C_LINE);
        gfx_draw_rect(x, row_y, EDIT_GUTTER - 4, EDIT_LINE_HEIGHT, C_GUTTER);
        char number[12];
        int digits = 0, v = line_no;
        if (v <= 0) v = 1;
        do { number[digits++] = (char)('0' + v % 10); v /= 10; } while (v && digits < 10);
        for (int d = 0; d < digits; ++d)
            gfx_draw_char(x + EDIT_GUTTER - 12 - d * 8, row_y, number[digits - 1 - d], C_MUTED);
        draw_line_text(x + EDIT_GUTTER, row_y, pos, end, &in_block_comment);

        if (line_no == (int)cursor_line && wm_get_focused_window() == window) {
            int cx = x + EDIT_GUTTER + (int)cursor_col * 8;
            if (cx < x + w - 2) {
                if (editor_overwrite && editor_cursor < editor_len && editor_buf[editor_cursor] != '\n')
                    gfx_draw_rect_outline(cx, row_y + 1, 8, EDIT_LINE_HEIGHT - 2, C_CURSOR);
                else
                    gfx_draw_vline(cx, row_y + 1, EDIT_LINE_HEIGHT - 2, C_CURSOR);
            }
        }
        if (end >= editor_len) break;
        pos = end + 1;
    }

    gfx_draw_rect(x, y + h - EDIT_STATUSBAR, w, EDIT_STATUSBAR, C_STATUS);
    char status[96];
    status[0] = '\0';
    strcpy(status, "Ln ");
    uint32_t ln = cursor_line, digits = 0;
    char rev[12];
    do { rev[digits++] = (char)('0' + ln % 10); ln /= 10; } while (ln && digits < 10);
    for (uint32_t d = 0; d < digits; ++d) {
        uint32_t n = strlen(status); status[n] = rev[digits - 1 - d]; status[n + 1] = 0;
    }
    strcat(status, "  Col ");
    uint32_t cn = cursor_col + 1, cd = 0;
    do { rev[cd++] = (char)('0' + cn % 10); cn /= 10; } while (cn && cd < 10);
    for (uint32_t d = 0; d < cd; ++d) {
        uint32_t n = strlen(status); status[n] = rev[cd - 1 - d]; status[n + 1] = 0;
    }
    strcat(status, editor_overwrite ? "  OVR" : "  INS");
    gfx_draw_text(x + 8, y + h - EDIT_STATUSBAR + 2, status, C_TEXT);
    if (editor_confirm_close)
        gfx_draw_text(x + 8, y + h - EDIT_STATUSBAR + 2, "Unsaved changes: F2 save, ESC discard", C_CURSOR);
    else if (!editor_saved_ok)
        gfx_draw_text(x + 8, y + h - EDIT_STATUSBAR + 2, "Save failed - check file path / disk space", C_CURSOR);
    else if (editor_help)
        gfx_draw_text(x + 8, y + h - EDIT_STATUSBAR + 2, "Arrows move  Tab complete/indent  Up/Down choose  F2 save  F1 hide", C_CURSOR);
    if (!editor_match_count && !editor_help && w > 360) {
        const char *signature = editor_find_signature();
        if (signature)
            gfx_draw_text(x + 150, y + h - EDIT_STATUSBAR + 2, signature, C_TYPE);
    }
    editor_draw_completions(window, x, y, w, text_y, visible_lines, cursor_line, cursor_col);
}
static void editor_invalidate(void) {
    if (editor_window)
        desktop_invalidate_rect(editor_window->x + 1, editor_window->y + 22,
                             editor_window->w - 2, editor_window->h - 23);
}
static void editor_save(void) {
    int result = ips_write_file(editor_path, editor_buf, editor_len);
    /* ips_write_file() returns 0 on success and -1 on failure. */
    if (result == 0) {
        editor_dirty = 0;
        editor_saved_ok = 1;
        editor_confirm_close = 0;
    } else {
        editor_saved_ok = 0;
    }
}
static void editor_insert(char c) {
    if (editor_overwrite && editor_cursor < editor_len && editor_buf[editor_cursor] != '\n') {
        editor_buf[editor_cursor++] = c;
        editor_dirty = 1;
        return;
    }
    if (editor_len >= EDIT_BUFFER_SIZE - 1) return;
    for (uint32_t i = editor_len; i > editor_cursor; --i)
        editor_buf[i] = editor_buf[i - 1];
    editor_buf[editor_cursor++] = c;
    ++editor_len;
    editor_buf[editor_len] = 0;
    editor_dirty = 1;
}
static void editor_delete_forward(void) {
    if (editor_cursor >= editor_len) return;
    for (uint32_t i = editor_cursor; i + 1 < editor_len; ++i)
        editor_buf[i] = editor_buf[i + 1];
    --editor_len;
    editor_buf[editor_len] = 0;
    editor_dirty = 1;
}
static int editor_pair_for(char opener, char *closer)
{
    switch (opener) {
        case '{': *closer = '}'; return 1;
        case '(': *closer = ')'; return 1;
        case '[': *closer = ']'; return 1;
        case '"': *closer = '"'; return 1;
        case '\'': *closer = '\''; return 1;
        default: return 0;
    }
}

static uint32_t editor_indent_end(uint32_t start, uint32_t end)
{
    while (start < end && (editor_buf[start] == ' ' || editor_buf[start] == '\t'))
        ++start;
    return start;
}

static void editor_insert_force(char c)
{
    int old_overwrite = editor_overwrite;
    editor_overwrite = 0;
    editor_insert(c);
    editor_overwrite = old_overwrite;
}

static void editor_insert_text_force(const char *text, uint32_t length)
{
    for (uint32_t i = 0; i < length; ++i)
        editor_insert_force(text[i]);
}

static void editor_handle_enter(void)
{
    uint32_t start = line_start(editor_buf, editor_cursor);
    uint32_t indent_end = editor_indent_end(start, editor_cursor);
    uint32_t indent_len = indent_end - start;
    char indent[EDIT_PATH_SIZE];
    uint32_t copy_len = indent_len;
    int between_braces = editor_cursor > 0 && editor_cursor < editor_len &&
                         editor_buf[editor_cursor - 1] == '{' &&
                         editor_buf[editor_cursor] == '}';
    int add_level = 0;

    if (copy_len >= sizeof(indent)) copy_len = sizeof(indent) - 1;
    for (uint32_t i = 0; i < copy_len; ++i) indent[i] = editor_buf[start + i];

    if (!between_braces && editor_cursor > start) {
        uint32_t p = editor_cursor;
        while (p > start && (editor_buf[p - 1] == ' ' || editor_buf[p - 1] == '\t')) --p;
        if (p > start && (editor_buf[p - 1] == '{' || editor_buf[p - 1] == ':'))
            add_level = 1;
    }

    editor_insert_force('\n');
    editor_insert_text_force(indent, copy_len);
    if (between_braces) {
        uint32_t inner_cursor;
        for (int i = 0; i < 4; ++i) editor_insert_force(' ');
        inner_cursor = editor_cursor;
        editor_insert_force('\n');
        editor_insert_text_force(indent, copy_len);
        /* Put the caret on the indented body line, before the auto-created
           closing brace line. */
        editor_cursor = inner_cursor;
    } else if (add_level) {
        for (int i = 0; i < 4; ++i) editor_insert_force(' ');
    }
}

static void editor_handle_typed_char(char c)
{
    char closer;

    /* If the matching closer was inserted automatically, move over it.
       For a brace pair opened with Enter, the closer is on the next line. */
    if ((c == '}' || c == ')' || c == ']' || c == '\'' || c == '"') &&
        editor_cursor < editor_len && editor_buf[editor_cursor] == c) {
        ++editor_cursor;
        return;
    }
    if (c == '}') {
        uint32_t look = editor_cursor;
        while (look < editor_len && (editor_buf[look] == ' ' ||
               editor_buf[look] == '\t' || editor_buf[look] == '\n'))
            ++look;
        if (look < editor_len && editor_buf[look] == '}') {
            editor_cursor = look + 1;
            return;
        }
    }

    /* Dedent a line when its first non-whitespace character is a closing brace. */
    if (c == '}') {
        uint32_t start = line_start(editor_buf, editor_cursor);
        int only_indent = 1;
        for (uint32_t i = start; i < editor_cursor; ++i)
            if (editor_buf[i] != ' ' && editor_buf[i] != '\t') { only_indent = 0; break; }
        if (only_indent) {
            int removed = 0;
            while (editor_cursor > start && removed < 4) {
                char prev = editor_buf[editor_cursor - 1];
                if (prev == '\t') {
                    --editor_cursor;
                    editor_delete_forward();
                    removed = 4;
                } else if (prev == ' ') {
                    --editor_cursor;
                    editor_delete_forward();
                    ++removed;
                } else break;
            }
        }
    }

    editor_insert_force(c);
    if (editor_pair_for(c, &closer)) {
        editor_insert_force(closer);
        --editor_cursor; /* leave the caret between the pair */
    }
}

static void editor_handle_backspace(void)
{
    char expected = 0;
    if (!editor_cursor) return;
    if (editor_pair_for(editor_buf[editor_cursor - 1], &expected) &&
        editor_cursor < editor_len && editor_buf[editor_cursor] == expected) {
        --editor_cursor;
        editor_delete_forward();
        editor_delete_forward();
        return;
    }
    --editor_cursor;
    editor_delete_forward();
}

static void editor_ensure_cursor_visible(void) {
    uint32_t ln = line_number_at(editor_cursor);
    int h = editor_window ? editor_window->h - 23 : 600;
    uint32_t visible = (uint32_t)((h - EDIT_TOPBAR - EDIT_STATUSBAR) / EDIT_LINE_HEIGHT);
    if (!visible) visible = 1;
    if (ln <= editor_scroll) editor_scroll = ln - 1;
    else if (ln > editor_scroll + visible) editor_scroll = ln - visible;
}

static void editor_key_event(Window_t *window, int key)
{
    int refresh_completions = 0;
    if (!window || window != editor_window || window->closed)
        return;

    if (key == KEY_F2) {
        editor_save();
    } else if (key == KEY_F1) {
        editor_help = !editor_help;
    } else if (key == KEY_ESC) {
        if (editor_match_count > 0) {
            editor_match_count = 0;
            editor_completion_dismissed = 1;
        } else if (editor_dirty && !editor_confirm_close) {
            editor_confirm_close = 1;
        } else {
            wm_destroy(editor_window);
            editor_window = 0;
            return;
        }
    } else if (key == KEY_LEFT) {
        if (editor_cursor) --editor_cursor;
        refresh_completions = 1;
    } else if (key == KEY_RIGHT) {
        if (editor_cursor < editor_len) ++editor_cursor;
        refresh_completions = 1;
    } else if (key == KEY_UP) {
        if (editor_match_count > 0) {
            editor_match_selected = (editor_match_selected + editor_match_count - 1) % editor_match_count;
        } else {
            editor_cursor = move_vertical(editor_cursor, -1);
            refresh_completions = 1;
        }
    } else if (key == KEY_DOWN) {
        if (editor_match_count > 0) {
            editor_match_selected = (editor_match_selected + 1) % editor_match_count;
        } else {
            editor_cursor = move_vertical(editor_cursor, 1);
            refresh_completions = 1;
        }
    } else if (key == KEY_HOME) {
        editor_cursor = line_start(editor_buf, editor_cursor);
        refresh_completions = 1;
    } else if (key == KEY_END) {
        editor_cursor = line_end(editor_buf, editor_cursor, editor_len);
        refresh_completions = 1;
    } else if (key == KEY_PAGE_UP || key == KEY_PAGE_DOWN) {
        int h = editor_window->h - 23;
        int rows = (h - EDIT_TOPBAR - EDIT_STATUSBAR) / EDIT_LINE_HEIGHT;
        if (rows < 1) rows = 1;
        for (int i = 0; i < rows; ++i)
            editor_cursor = move_vertical(editor_cursor, key == KEY_PAGE_UP ? -1 : 1);
        refresh_completions = 1;
    } else if (key == KEY_BACKSPACE || key == '\b') {
        editor_handle_backspace();
        editor_completion_dismissed = 0;
        refresh_completions = 1;
    } else if (key == KEY_DELETE) {
        editor_delete_forward();
        editor_completion_dismissed = 0;
        refresh_completions = 1;
    } else if (key == KEY_INSERT) {
        editor_overwrite = !editor_overwrite;
    } else if (key == KEY_ENTER || key == '\n') {
        editor_handle_enter();
        editor_completion_dismissed = 0;
        refresh_completions = 1;
    } else if (key == KEY_TAB || key == '\t') {
        if (editor_match_count > 0) {
            editor_accept_completion();
        } else {
            for (int i = 0; i < 4; ++i) editor_insert(' ');
            editor_completion_dismissed = 0;
            refresh_completions = 1;
        }
    } else if (key >= 32 && key <= 126) {
        editor_handle_typed_char((char)key);
        editor_completion_dismissed = 0;
        refresh_completions = 1;
    }

    if (refresh_completions)
        editor_refresh_completions();
    editor_ensure_cursor_visible();
    editor_invalidate();
}

static void editor_mouse_event(Window_t *window, int client_x, int client_y, int buttons)
{
    uint32_t line_no, pos, end;
    uint32_t target_col;
    int text_y;
    (void)buttons;

    if (!window || window != editor_window || window->closed)
        return;
    if (client_y < EDIT_TOPBAR || client_x < EDIT_GUTTER)
        return;

    text_y = client_y - EDIT_TOPBAR;
    if (text_y < 0 || text_y >= window->h - 23 - EDIT_TOPBAR - EDIT_STATUSBAR)
        return;

    line_no = editor_scroll + (uint32_t)(text_y / EDIT_LINE_HEIGHT) + 1u;
    pos = line_start_by_number(line_no);
    end = line_end(editor_buf, pos, editor_len);
    target_col = (uint32_t)((client_x - EDIT_GUTTER) / 8);

    editor_cursor = pos;
    while (editor_cursor < end && target_col) {
        uint32_t width = editor_buf[editor_cursor] == '\t'
            ? 4u - (column_at(editor_cursor) & 3u) : 1u;
        if (width > target_col) break;
        target_col -= width;
        ++editor_cursor;
    }

    editor_completion_dismissed = 0;
    editor_refresh_completions();
    editor_ensure_cursor_visible();
    editor_invalidate();
}

void editor_poll(void)
{
    if (editor_window && editor_window->closed) {
        /* Clicking the window close button saves dirty text rather than
           silently discarding it. ESC twice remains the explicit discard path. */
        if (editor_dirty)
            editor_save();
        wm_destroy(editor_window);
        editor_window = 0;
    }
}

void run(const char *file)
{
    uint32_t path_len = 0, loaded = 0, file_size = 0;
    int sw, sh, ww, wh;

    if (!file) return;
    if (editor_window && !editor_window->closed) {
        wm_focus(editor_window);
        return;
    }

    while (file[path_len] && path_len < EDIT_PATH_SIZE - 1) {
        editor_path[path_len] = file[path_len];
        ++path_len;
    }
    editor_path[path_len] = 0;
    if (file[path_len]) {
        term_print("edit: path is too long\n");
        return;
    }

    /* Check the file size before reading. The FAT32 API rejects files larger
       than the supplied buffer; ignoring that error used to open them as
       empty documents, risking accidental truncation on save. */
    if (ips_stat_path(editor_path, NULL, &file_size) != 0) {
        term_print("edit: cannot find or stat file\n");
        return;
    }
    if (file_size >= EDIT_BUFFER_SIZE) {
        term_print("edit: file is larger than the 64 KiB editor limit\n");
        return;
    }

    memset(editor_buf, 0, sizeof(editor_buf));
    editor_len = editor_cursor = editor_scroll = 0;
    editor_dirty = editor_overwrite = editor_confirm_close = editor_help = 0;
    editor_saved_ok = 1;
    editor_match_count = editor_match_selected = 0;
    editor_completion_dismissed = 0;
    if (ips_read_file(editor_path, editor_buf, EDIT_BUFFER_SIZE - 1, &loaded) != 0 ||
        loaded != file_size) {
        term_print("edit: failed to read file; original file was not changed\n");
        return;
    }
    editor_len = loaded;
    editor_buf[editor_len] = 0;

    sw = (int)gfx_width();
    sh = (int)gfx_height();
    ww = sw > 1000 ? 900 : sw - 40;
    wh = sh > 700 ? 620 : sh - 60;
    if (ww < 320) ww = sw;
    if (wh < 240) wh = sh;

    editor_window = wm_create((sw - ww) / 2, (sh - wh) / 2,
                              ww, wh, editor_path, 1);
    if (!editor_window) {
        term_print("edit: unable to create editor window\n");
        return;
    }

    wm_set_renderer(editor_window, editor_render);
    wm_set_input_handlers(editor_window, editor_key_event, editor_mouse_event);
    wm_focus(editor_window);
    editor_invalidate();
}

