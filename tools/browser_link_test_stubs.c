/* Link-only stand-ins for kernel services used by the standalone Browser ELF. */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include "../src/include/window.h"
#include "../src/include/task.h"
#include "../src/include/net.h"
#include "../src/include/time.h"
#include "../src/include/stdlib.h"
#include "../src/include/stdio.h"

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
int memcmp(const void *left, const void *right, size_t count)
{
    const unsigned char *a = (const unsigned char *)left;
    const unsigned char *b = (const unsigned char *)right;
    while (count--) {
        if (*a != *b) return (int)*a - (int)*b;
        ++a; ++b;
    }
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) ++n; return n; }
void *memchr(const void *p, int c, size_t n)
{ const unsigned char *b = (const unsigned char *)p; while (n--) { if (*b == (unsigned char)c) return (void *)b; ++b; } return 0; }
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
int snprintf(char *out, size_t cap, const char *format, ...)
{
    (void)format;
    (void)sizeof(va_list);
    if (cap) out[0] = '\0';
    return 0;
}
int vsnprintf(char *out, size_t cap, const char *format, va_list args)
{ (void)format; (void)args; if (cap) out[0] = '\0'; return 0; }
int printf(const char *format, ...) { (void)format; return 0; }
int rand(void) { return 0; }
void srand(unsigned int seed) { (void)seed; }
void *malloc(size_t size) { (void)size; return 0; }
void *calloc(size_t count, size_t size) { (void)count; (void)size; return 0; }
void *realloc(void *ptr, size_t size) { (void)ptr; (void)size; return 0; }
void free(void *ptr) { (void)ptr; }
unsigned long long __udivdi3(unsigned long long n, unsigned long long d)
{ (void)n; (void)d; return 0; }
time_t time(time_t *out) { if (out) *out = 0; return 0; }
struct tm *gmtime(const time_t *value) { (void)value; return 0; }

window_t window_create(const window_config_t *config) { (void)config; return 1u; }
void window_destroy(window_t window) { (void)window; }
void window_show(window_t window) { (void)window; }
void window_hide(window_t window) { (void)window; }
void window_minimize(window_t window) { (void)window; }
void window_toggle_maximize(window_t window) { (void)window; }
int window_is_minimized(window_t window) { (void)window; return 0; }
int window_is_maximized(window_t window) { (void)window; return 0; }
int window_is_open(window_t window) { (void)window; return 0; }
void window_set_title(window_t window, const char *title) { (void)window; (void)title; }
void window_set_position(window_t window, int x, int y) { (void)window; (void)x; (void)y; }
void window_set_size(window_t window, int width, int height) { (void)window; (void)width; (void)height; }
void window_get_client_size(window_t window, int *width, int *height)
{ (void)window; if (width) *width = 800; if (height) *height = 600; }
void window_set_render_callback(window_t window, window_render_fn callback)
{ (void)window; (void)callback; }
void window_set_input_callbacks(window_t window, window_key_fn key, window_mouse_fn mouse)
{ (void)window; (void)key; (void)mouse; }
void window_set_gl_render_callback(window_t window, window_gl_render_fn callback)
{ (void)window; (void)callback; }
void window_invalidate(window_t window) { (void)window; }
void window_draw_clear(window_t window, unsigned int color) { (void)window; (void)color; }
void window_draw_pixel(window_t window, int x, int y, unsigned int color)
{ (void)window; (void)x; (void)y; (void)color; }
void window_draw_char(window_t window, int x, int y, char ch, unsigned int fg, unsigned int bg)
{ (void)window; (void)x; (void)y; (void)ch; (void)fg; (void)bg; }
void window_draw_line(window_t window, int x0, int y0, int x1, int y1, unsigned int color)
{ (void)window; (void)x0; (void)y0; (void)x1; (void)y1; (void)color; }
void window_draw_rect(window_t window, int x, int y, int width, int height, unsigned int color)
{ (void)window; (void)x; (void)y; (void)width; (void)height; (void)color; }
void window_draw_rect_outline(window_t window, int x, int y, int width, int height, unsigned int color)
{ (void)window; (void)x; (void)y; (void)width; (void)height; (void)color; }
void window_draw_circle(window_t window, int x, int y, int radius, unsigned int color)
{ (void)window; (void)x; (void)y; (void)radius; (void)color; }
void window_draw_text(window_t window, int x, int y, const char *text, unsigned int color)
{ (void)window; (void)x; (void)y; (void)text; (void)color; }

uint32_t task_create(task_entry_t entry, void *arg) { (void)entry; (void)arg; return 1u; }
void task_yield(void) { }
void task_sleep(uint32_t milliseconds) { (void)milliseconds; }
void task_exit(void) { }
uint32_t task_get_id(void) { return 1u; }
uint64_t task_uptime_ms(void) { return 1u; }
int cpu_rdrand32(uint32_t *value) { if (value) *value = 1u; return 1; }
int net_http_get(const char *url, char *response, uint32_t capacity, uint32_t *received)
{ (void)url; (void)response; (void)capacity; if (received) *received = 0u; return -1; }
int net_tcp_connect(const char *host, uint16_t port) { (void)host; (void)port; return -1; }
int net_tcp_write(const void *data, uint32_t size) { (void)data; (void)size; return -1; }
int net_tcp_read(void *data, uint32_t size, uint32_t timeout)
{ (void)data; (void)size; (void)timeout; return -1; }
void net_tcp_close(void) { }
uint32_t gfx_width(void) { return 800u; }
uint32_t gfx_height(void) { return 600u; }

char readKey(void) { return 0; }

/* Public API stand-ins used by the standalone GET utility link test. */
int net_is_ready(void) { return 1; }
char *getcwd(char *buffer, size_t size)
{ if (!buffer || size < 2u) return 0; buffer[0] = '/'; buffer[1] = '\0'; return buffer; }
FILE *fopen(const char *path, const char *mode)
{ (void)path; (void)mode; return (FILE *)(uintptr_t)1u; }
size_t fread(void *data, size_t size, size_t count, FILE *stream)
{ (void)data; (void)size; (void)count; (void)stream; return 0; }
size_t fwrite(const void *data, size_t size, size_t count, FILE *stream)
{ (void)data; (void)size; (void)stream; return count; }
int fseek(FILE *stream, long offset, int origin)
{ (void)stream; (void)offset; (void)origin; return 0; }
long ftell(FILE *stream) { (void)stream; return 0; }
int fclose(FILE *stream) { (void)stream; return 0; }
void term_print(const char *text) { (void)text; }
void term_print_int(int value) { (void)value; }
