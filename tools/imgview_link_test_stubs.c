/* Link-only stand-ins for kernel services used by the standalone imgview ELF. */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include "../src/include/window.h"
#include "../src/include/task.h"
#include "../src/include/stdio.h"
#include "../src/include/stdlib.h"
#include "../src/include/string.h"

void *memcpy(void *dst, const void *src, size_t count)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (count--) *d++ = *s++;
    return dst;
}
void *memset(void *dst, int value, size_t count)
{
    unsigned char *d = (unsigned char *)dst;
    while (count--) *d++ = (unsigned char)value;
    return dst;
}
void *memmove(void *dst, const void *src, size_t count)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;
    if ((uintptr_t)d < (uintptr_t)s) {
        for (i = 0; i < count; ++i) d[i] = s[i];
    } else if ((uintptr_t)d > (uintptr_t)s) {
        for (i = count; i > 0; --i) d[i - 1] = s[i - 1];
    }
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
void *malloc(size_t size) { (void)size; return (void *)(uintptr_t)0x1000u; }
void *realloc(void *ptr, size_t size) { (void)ptr; (void)size; return (void *)(uintptr_t)0x1000u; }
void free(void *ptr) { (void)ptr; }
void abort(void) { }

FILE *fopen(const char *path, const char *mode) { (void)path; (void)mode; return (FILE *)(uintptr_t)1u; }
int fclose(FILE *stream) { (void)stream; return 0; }
size_t fread(void *ptr, size_t size, size_t count, FILE *stream)
{ (void)ptr; (void)size; (void)count; (void)stream; return 0; }
int fseek(FILE *stream, long offset, int origin)
{ (void)stream; (void)offset; (void)origin; return 0; }
long ftell(FILE *stream) { (void)stream; return 0; }

window_t window_create(const window_config_t *config) { (void)config; return 1u; }
void window_destroy(window_t window) { (void)window; }
int window_is_open(window_t window) { (void)window; return 0; }
void window_set_render_callback(window_t window, window_render_fn callback)
{ (void)window; (void)callback; }
void window_set_input_callbacks(window_t window, window_key_fn key, window_mouse_fn mouse)
{ (void)window; (void)key; (void)mouse; }
void window_invalidate(window_t window) { (void)window; }
void window_set_title(window_t window, const char *title) { (void)window; (void)title; }
void window_draw_clear(window_t window, unsigned int color) { (void)window; (void)color; }
void window_draw_text(window_t window, int x, int y, const char *text, unsigned int color)
{ (void)window; (void)x; (void)y; (void)text; (void)color; }
int window_draw_image(window_t window, int x, int y, const GfxImage *image)
{ (void)window; (void)x; (void)y; (void)image; return 0; }
uint32_t gfx_width(void) { return 800u; }
uint32_t gfx_height(void) { return 600u; }
uint32_t task_create(task_entry_t entry, void *arg) { (void)entry; (void)arg; return 1u; }
void task_sleep(uint32_t milliseconds) { (void)milliseconds; }
char readKey(void) { return 0; }
void term_print(const char *text) { (void)text; }
