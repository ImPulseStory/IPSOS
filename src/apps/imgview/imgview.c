#include "../../include/window.h"
#include "../../include/gfx.h"
#include "../../include/keyboard.h"
#include "../../include/task.h"
#include "../../include/stdio.h"
#include "../../include/stdlib.h"
#include "../../include/string.h"
#include <stdint.h>
#include <stddef.h>
#include <limits.h>

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_SIMD
#define STBI_MAX_DIMENSIONS 8192
#include "../../../external/src/stb/stb_image.h"

#define IMGVIEW_FILE_LIMIT       (16u * 1024u * 1024u)
#define IMGVIEW_PIXEL_LIMIT      4194304u
#define IMGVIEW_VIEWPORT_TOP     34
#define IMGVIEW_BACKGROUND       GFX_RGB(25, 30, 39)
#define IMGVIEW_STATUS_COLOR     GFX_RGB(184, 197, 213)
#define IMGVIEW_ERROR_COLOR      GFX_RGB(255, 142, 132)
#define IMGVIEW_MAX_ZOOM         4000u
#define IMGVIEW_MIN_ZOOM         250u
#define IMGVIEW_ZOOM_STEP        250u

extern char readKey(void);
extern void term_print(const char *text);

static window_t imgview_window;
static uint32_t *imgview_pixels;
static uint32_t imgview_width;
static uint32_t imgview_height;
static uint32_t *imgview_view_pixels;
static uint32_t imgview_view_capacity;
static uint32_t imgview_zoom = 1000u;
static uint8_t imgview_fit = 1u;
static uint8_t imgview_quit;
static char imgview_title[96] = "IPSOS Image Viewer";
static char imgview_info[112] = "1: fit   0: 100%   +/-: zoom   Esc: close";

static int imgview_read_file(const char *path, uint8_t **out_data, uint32_t *out_size)
{
    FILE *file;
    long length;
    uint8_t *data;
    size_t read_count;

    if (!path || !*path || !out_data || !out_size)
        return -1;
    *out_data = 0;
    *out_size = 0;

    file = fopen(path, "rb");
    if (!file)
        return -1;
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) <= 0 ||
        (unsigned long)length > IMGVIEW_FILE_LIMIT || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return -1;
    }

    data = (uint8_t *)malloc((size_t)length);
    if (!data) {
        fclose(file);
        return -1;
    }
    read_count = fread(data, 1u, (size_t)length, file);
    if (fclose(file) != 0 || read_count != (size_t)length) {
        free(data);
        return -1;
    }
    *out_data = data;
    *out_size = (uint32_t)length;
    return 0;
}

static uint32_t imgview_blend_channel(uint32_t source, uint32_t alpha,
                                      uint32_t background)
{
    return (source * alpha + background * (255u - alpha) + 127u) / 255u;
}

static int imgview_decode(const uint8_t *data, uint32_t size)
{
    int width = 0, height = 0, source_channels = 0;
    stbi_uc *rgba;
    uint32_t pixel_count;
    uint32_t *pixels;

    if (!data || !size || size > (uint32_t)INT_MAX)
        return -1;
    if (!stbi_info_from_memory(data, (int)size, &width, &height, &source_channels))
        return -1;
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192)
        return -1;

    if ((uint32_t)width > IMGVIEW_PIXEL_LIMIT / (uint32_t)height)
        return -1;
    pixel_count = (uint32_t)width * (uint32_t)height;
    if (pixel_count > IMGVIEW_PIXEL_LIMIT || pixel_count > SIZE_MAX / 4u)
        return -1;

    rgba = stbi_load_from_memory(data, (int)size, &width, &height, &source_channels, 4);
    if (!rgba)
        return -1;
    /* Revalidate decoder output before trusting its dimensions for indexing. */
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
        (uint32_t)width > IMGVIEW_PIXEL_LIMIT / (uint32_t)height ||
        (uint32_t)width * (uint32_t)height != pixel_count) {
        stbi_image_free(rgba);
        return -1;
    }

    pixels = (uint32_t *)malloc((size_t)pixel_count * sizeof(uint32_t));
    if (!pixels) {
        stbi_image_free(rgba);
        return -1;
    }

    for (uint32_t i = 0; i < (uint32_t)pixel_count; ++i) {
        uint32_t r = imgview_blend_channel(rgba[i * 4u + 0u], rgba[i * 4u + 3u], 48u);
        uint32_t g = imgview_blend_channel(rgba[i * 4u + 1u], rgba[i * 4u + 3u], 54u);
        uint32_t b = imgview_blend_channel(rgba[i * 4u + 2u], rgba[i * 4u + 3u], 64u);
        pixels[i] = GFX_RGB(r, g, b);
    }

    stbi_image_free(rgba);
    imgview_pixels = pixels;
    imgview_width = (uint32_t)width;
    imgview_height = (uint32_t)height;
    return 0;
}

static int imgview_ensure_view_buffer(uint32_t pixels)
{
    uint32_t *replacement;
    if (pixels <= imgview_view_capacity)
        return 0;
    if (pixels > IMGVIEW_PIXEL_LIMIT)
        return -1;
    replacement = (uint32_t *)realloc(imgview_view_pixels,
                                      (size_t)pixels * sizeof(uint32_t));
    if (!replacement)
        return -1;
    imgview_view_pixels = replacement;
    imgview_view_capacity = pixels;
    return 0;
}

static uint32_t imgview_min_u32(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}

static void imgview_render(window_t window, int client_width, int client_height)
{
    uint32_t scale_num, scale_den;
    uint32_t draw_width, draw_height;
    uint32_t visible_width, visible_height;
    uint32_t source_x, source_y;
    uint32_t destination_x, destination_y;
    uint32_t viewport_height;
    GfxImage image;

    window_draw_clear(window, IMGVIEW_BACKGROUND);
    if (!imgview_pixels || client_width <= 0 || client_height <= IMGVIEW_VIEWPORT_TOP) {
        window_draw_text(window, 12, 12, "No image loaded", IMGVIEW_ERROR_COLOR);
        return;
    }

    window_draw_text(window, 10, 9, imgview_info, IMGVIEW_STATUS_COLOR);
    viewport_height = (uint32_t)(client_height - IMGVIEW_VIEWPORT_TOP);

    if (imgview_fit) {
        uint32_t width_limited = ((uint32_t)client_width * 1000u) / imgview_width;
        uint32_t height_limited = (viewport_height * 1000u) / imgview_height;
        scale_num = width_limited < height_limited ? width_limited : height_limited;
        if (!scale_num) scale_num = 1u;
        scale_den = 1000u;
    } else {
        scale_num = imgview_zoom;
        scale_den = 1000u;
    }

    draw_width = (imgview_width * scale_num) / scale_den;
    draw_height = (imgview_height * scale_num) / scale_den;
    if (!draw_width) draw_width = 1u;
    if (!draw_height) draw_height = 1u;

    visible_width = imgview_min_u32(draw_width, (uint32_t)client_width);
    visible_height = imgview_min_u32(draw_height, viewport_height);
    if (!visible_width || !visible_height ||
        imgview_ensure_view_buffer(visible_width * visible_height) != 0) {
        window_draw_text(window, 10, IMGVIEW_VIEWPORT_TOP + 10,
                         "Not enough memory to display this image", IMGVIEW_ERROR_COLOR);
        return;
    }

    source_x = draw_width > visible_width ? (draw_width - visible_width) / 2u : 0u;
    source_y = draw_height > visible_height ? (draw_height - visible_height) / 2u : 0u;
    destination_x = draw_width > visible_width ? 0u : (uint32_t)(client_width - (int)draw_width) / 2u;
    destination_y = draw_height > visible_height ? IMGVIEW_VIEWPORT_TOP :
        IMGVIEW_VIEWPORT_TOP + (viewport_height - draw_height) / 2u;

    for (uint32_t y = 0; y < visible_height; ++y) {
        uint32_t virtual_y = source_y + y;
        uint32_t image_y = (virtual_y * scale_den) / scale_num;
        if (image_y >= imgview_height) image_y = imgview_height - 1u;
        for (uint32_t x = 0; x < visible_width; ++x) {
            uint32_t virtual_x = source_x + x;
            uint32_t image_x = (virtual_x * scale_den) / scale_num;
            if (image_x >= imgview_width) image_x = imgview_width - 1u;
            imgview_view_pixels[y * visible_width + x] =
                imgview_pixels[image_y * imgview_width + image_x];
        }
    }

    image.width = visible_width;
    image.height = visible_height;
    image.pixels = imgview_view_pixels;
    image.flags = 0u;
    image.transparent_color = 0u;
    (void)window_draw_image(window, (int)destination_x, (int)destination_y, &image);
}

static void imgview_update_status(void)
{
    if (imgview_fit)
        strcpy(imgview_info, "FIT   1: fit   0: 100%   +/-: zoom   Esc: close");
    else if (imgview_zoom == 1000u)
        strcpy(imgview_info, "100%   1: fit   0: 100%   +/-: zoom   Esc: close");
    else
        strcpy(imgview_info, "ZOOM   1: fit   0: 100%   +/-: zoom   Esc: close");
    window_invalidate(imgview_window);
}

static void imgview_key(window_t window, int key)
{
    (void)window;
    if (key == KEY_ESC) {
        imgview_quit = 1u;
    } else if (key == '1') {
        imgview_fit = 1u;
        imgview_update_status();
    } else if (key == '0') {
        imgview_fit = 0u;
        imgview_zoom = 1000u;
        imgview_update_status();
    } else if (key == '+' || key == '=') {
        imgview_fit = 0u;
        if (imgview_zoom < IMGVIEW_MAX_ZOOM) {
            imgview_zoom += IMGVIEW_ZOOM_STEP;
            if (imgview_zoom > IMGVIEW_MAX_ZOOM) imgview_zoom = IMGVIEW_MAX_ZOOM;
        }
        imgview_update_status();
    } else if (key == '-') {
        imgview_fit = 0u;
        if (imgview_zoom > IMGVIEW_MIN_ZOOM + IMGVIEW_ZOOM_STEP)
            imgview_zoom -= IMGVIEW_ZOOM_STEP;
        else
            imgview_zoom = IMGVIEW_MIN_ZOOM;
        imgview_update_status();
    }
}

int main(int argc, char **argv, char **envp)
{
    uint8_t *file_data = 0;
    uint32_t file_size = 0;
    window_config_t config;
    int screen_width = (int)gfx_width();
    int screen_height = (int)gfx_height();
    int result = 1;

    (void)envp;
    if (argc < 2 || !argv[1]) {
        term_print("Usage: imgview <path-to-png-or-jpg>\n");
        return 1;
    }
    if (imgview_read_file(argv[1], &file_data, &file_size) != 0) {
        term_print("imgview: cannot read file (16 MiB limit)\n");
        return 1;
    }
    if (imgview_decode(file_data, file_size) != 0) {
        term_print("imgview: invalid, unsupported or oversized PNG/JPEG\n");
        free(file_data);
        return 1;
    }
    free(file_data);

    if (screen_width < 640) screen_width = 640;
    if (screen_height < 480) screen_height = 480;
    strncpy(imgview_title, argv[1], sizeof(imgview_title) - 1u);
    imgview_title[sizeof(imgview_title) - 1u] = '\0';
    config.title = imgview_title;
    config.width = screen_width > 1100 ? 1000 : screen_width - 80;
    config.height = screen_height > 760 ? 680 : screen_height - 80;
    config.x = (screen_width - config.width) / 2;
    config.y = (screen_height - config.height) / 2;
    config.visible = 1;

    imgview_window = window_create(&config);
    if (!imgview_window) {
        term_print("imgview: cannot create window\n");
        goto cleanup;
    }
    window_set_render_callback(imgview_window, imgview_render);
    window_set_input_callbacks(imgview_window, imgview_key, 0);
    window_invalidate(imgview_window);

    while (window_is_open(imgview_window) && !imgview_quit) {
        int key;
        while ((key = (unsigned char)readKey()) != 0)
            imgview_key(imgview_window, key);
        task_sleep(16u);
    }
    window_destroy(imgview_window);
    imgview_window = 0;
    result = 0;

cleanup:
    if (imgview_view_pixels) free(imgview_view_pixels);
    if (imgview_pixels) free(imgview_pixels);
    return result;
}
