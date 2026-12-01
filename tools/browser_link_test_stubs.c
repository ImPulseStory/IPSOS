/* Link-only stand-ins for kernel services used by the standalone Browser ELF. */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include "../src/include/desktop.h"
#include "../src/include/gfx.h"
#include "../src/include/net.h"
#include "../src/include/task.h"

void *memcpy(void *dst, const void *src, size_t count)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (count--) *d++ = *s++;
    return dst;
}
void *memmove(void *dst, const void *src, size_t count)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) {
        for (size_t i = 0; i < count; ++i) d[i] = s[i];
    } else if (d > s) {
        while (count) { --count; d[count] = s[count]; }
    }
    return dst;
}
void *memset(void *dst, int value, size_t count)
{
    unsigned char *d = (unsigned char *)dst;
    while (count--) *d++ = (unsigned char)value;
    return dst;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) ++n; return n; }
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) { } return r; }
char *strncpy(char *d, const char *s, size_t n)
{
    char *r = d; size_t i = 0;
    for (; i < n && s[i]; ++i) d[i] = s[i];
    for (; i < n; ++i) d[i] = '\0';
    return r;
}
char *strcat(char *d, const char *s) { char *r = d; while (*d) ++d; while ((*d++ = *s++)) { } return r; }
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b) { ++a; ++b; --n; }
    return n ? (unsigned char)*a - (unsigned char)*b : 0;
}
static char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
int strncasecmp(const char *a, const char *b, size_t n)
{
    while (n && *a && lower_ascii(*a) == lower_ascii(*b)) { ++a; ++b; --n; }
    return n ? (unsigned char)lower_ascii(*a) - (unsigned char)lower_ascii(*b) : 0;
}
char *strchr(const char *s, int c)
{
    for (;;) { if (*s == (char)c) return (char *)s; if (!*s) return 0; ++s; }
}
char *strrchr(const char *s, int c)
{
    const char *last = 0;
    for (;;) { if (*s == (char)c) last = s; if (!*s) return (char *)last; ++s; }
}
char *strstr(const char *h, const char *n)
{
    size_t z = strlen(n);
    if (!z) return (char *)h;
    for (; *h; ++h) if (strncmp(h, n, z) == 0) return (char *)h;
    return 0;
}
int snprintf(char *out, size_t cap, const char *fmt, ...)
{
    (void)fmt;
    if (cap) out[0] = '\0';
    return 0;
}
void desktop_invalidate_rect(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void wm_focus(Window_t *w) { (void)w; }
void wm_destroy(Window_t *w) { (void)w; }
void wm_set_title(Window_t *w, const char *t) { (void)w; (void)t; }
Window_t *wm_create(int x, int y, int w, int h, const char *t, int v)
{ static Window_t window; (void)x; (void)y; (void)w; (void)h; (void)t; (void)v; return &window; }
void wm_set_renderer(Window_t *w, WindowRenderFn r) { (void)w; (void)r; }
void wm_set_input_handlers(Window_t *w, WindowKeyFn k, WindowMouseFn m) { (void)w; (void)k; (void)m; }
uint32_t gfx_width(void) { return 800u; }
uint32_t gfx_height(void) { return 600u; }
void gfx_draw_hline(int x, int y, int w, uint32_t c) { (void)x; (void)y; (void)w; (void)c; }
void gfx_draw_rect(int x, int y, int w, int h, uint32_t c) { (void)x; (void)y; (void)w; (void)h; (void)c; }
void gfx_draw_char(int x, int y, char ch, uint32_t c) { (void)x; (void)y; (void)ch; (void)c; }
void gfx_draw_text(int x, int y, const char *t, uint32_t c) { (void)x; (void)y; (void)t; (void)c; }
int net_http_get(const char *u, char *r, uint32_t c, uint32_t *n)
{ (void)u; (void)r; (void)c; if (n) *n = 0; return -1; }
void task_yield(void) { }
