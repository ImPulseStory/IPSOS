#include "file_manager.h"
#include "../edit/edit.h"
#include "../../include/desktop.h"
#include "../../include/gfx.h"
#include "../../include/ipsfs.h"
#include "../../include/keyboard.h"
#include "../../include/fcntl.h"
#include "../../include/unistd.h"
#include "../../include/exec.h"
#include <stdint.h>
#include <string.h>

#define FM_MAX_ENTRIES 127
#define FM_PATH_SIZE   256
#define FM_ROW_HEIGHT  18
#define FM_LIST_TOP    34

#define FM_BG          GFX_RGB(20, 23, 30)
#define FM_TOOLBAR     GFX_RGB(31, 38, 49)
#define FM_SELECTED    GFX_RGB(48, 68, 91)
#define FM_TEXT        GFX_RGB(216, 222, 232)
#define FM_MUTED       GFX_RGB(133, 147, 166)
#define FM_DIR_COLOR   GFX_RGB(105, 190, 245)
#define FM_FILE_COLOR  GFX_RGB(205, 211, 222)
#define FM_STATUS_BG   GFX_RGB(31, 38, 49)

struct FmEntry {
    char name[IPSFS_NAME_MAX];
    uint8_t type;
    uint32_t size;
};

static Window_t *fm_window;
static char fm_path[FM_PATH_SIZE] = "/";
static char fm_list_buffer[IPSFS_LIST_BUFFER_SIZE];
static struct FmEntry fm_entries[FM_MAX_ENTRIES];
static int fm_entry_count;
static int fm_selected;
static int fm_scroll;
static int fm_create_mode; /* 0 none, 1 file, 2 directory */
static char fm_create_name[IPSFS_NAME_MAX];
static int fm_create_length;
static char fm_status[96] = "Ready";

static void fm_invalidate(void)
{
    if (fm_window)
        desktop_invalidate_rect(fm_window->x + 1, fm_window->y + 22,
                                fm_window->w - 2, fm_window->h - 23);
}

static int fm_append_path(char *out, const char *base, const char *name)
{
    uint32_t p = 0, n = 0;
    if (!out || !base || !name) return -1;
    while (base[p] && p < FM_PATH_SIZE - 1) { out[p] = base[p]; ++p; }
    if (base[p]) return -1;
    if (p == 0) out[p++] = '/';
    if (p > 1 && out[p - 1] != '/') out[p++] = '/';
    while (name[n] && p < FM_PATH_SIZE - 1) out[p++] = name[n++];
    if (name[n]) return -1;
    out[p] = '\0';
    return 0;
}

static void fm_refresh(void)
{
    int listed;
    uint32_t pos = 0;

    fm_entry_count = 0;
    fm_selected = -1;
    fm_scroll = 0;
    if (fm_window)
        wm_set_title(fm_window, fm_path);
    listed = ips_list(fm_path, fm_list_buffer, (int)sizeof(fm_list_buffer));
    if (listed < 0) {
        strcpy(fm_status, "Cannot read directory");
        fm_invalidate();
        return;
    }

    while (fm_list_buffer[pos] && fm_entry_count < FM_MAX_ENTRIES) {
        uint32_t begin = pos, length;
        char child_path[FM_PATH_SIZE];
        struct FmEntry *entry = &fm_entries[fm_entry_count];
        uint8_t type = TYPE_FILE;
        uint32_t size = 0;

        while (fm_list_buffer[pos] && fm_list_buffer[pos] != '\n') ++pos;
        length = pos - begin;
        if (fm_list_buffer[pos] == '\n') ++pos;
        if (!length || length >= IPSFS_NAME_MAX) continue;

        memcpy(entry->name, fm_list_buffer + begin, length);
        entry->name[length] = '\0';
        if (fm_append_path(child_path, fm_path, entry->name) != 0)
            continue;
        if (ips_stat_path(child_path, &type, &size) != 0)
            continue;

        entry->type = type;
        entry->size = size;
        ++fm_entry_count;
    }

    if (fm_entry_count > 0) fm_selected = 0;
    strcpy(fm_status, "Enter: open   Backspace: parent   N: file   D: folder");
    fm_invalidate();
}

static void fm_append_number(char *out, uint32_t value)
{
    char digits[12];
    int count = 0;
    do {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value && count < (int)sizeof(digits));
    while (count) {
        uint32_t n = (uint32_t)strlen(out);
        out[n] = digits[--count];
        out[n + 1] = '\0';
    }
}

static void fm_render(Window_t *window)
{
    int x, y, w, h;
    int rows;
    if (!window) return;
    x = window->x + 1;
    y = window->y + 22;
    w = window->w - 2;
    h = window->h - 23;
    if (w <= 0 || h <= 0) return;

    gfx_draw_rect(x, y, w, h, FM_BG);
    gfx_draw_rect(x, y, w, 26, FM_TOOLBAR);
    gfx_draw_text(x + 8, y + 6, "UP   NEW FILE   NEW DIR   REFRESH", FM_TEXT);
    gfx_draw_text(x + 8, y + 30, fm_path, FM_DIR_COLOR);
    if (fm_entry_count == 0)
        gfx_draw_text(x + 10, y + FM_LIST_TOP, "(empty directory)", FM_MUTED);

    rows = (h - FM_LIST_TOP - 28) / FM_ROW_HEIGHT;
    if (rows < 0) rows = 0;
    for (int i = 0; i < rows && fm_scroll + i < fm_entry_count; ++i) {
        int entry_index = fm_scroll + i;
        int row_y = y + FM_LIST_TOP + i * FM_ROW_HEIGHT;
        char label[80];
        label[0] = '\0';
        if (entry_index == fm_selected)
            gfx_draw_rect(x + 4, row_y - 1, w - 8, FM_ROW_HEIGHT, FM_SELECTED);

        if (fm_entries[entry_index].type == TYPE_DIR) {
            strcpy(label, "[DIR]  ");
            strcat(label, fm_entries[entry_index].name);
            strcat(label, "/");
            gfx_draw_text(x + 10, row_y, label, FM_DIR_COLOR);
        } else {
            strcpy(label, "[FILE] ");
            strcat(label, fm_entries[entry_index].name);
            gfx_draw_text(x + 10, row_y, label, FM_FILE_COLOR);

            label[0] = '\0';
            fm_append_number(label, fm_entries[entry_index].size);
            strcat(label, " B");
            gfx_draw_text(x + w - 92, row_y, label, FM_MUTED);
        }
    }

    gfx_draw_rect(x, y + h - 24, w, 24, FM_STATUS_BG);
    if (fm_create_mode) {
        char prompt[96];
        strcpy(prompt, fm_create_mode == 1 ? "New file: " : "New folder: ");
        strcat(prompt, fm_create_name);
        strcat(prompt, "_");
        gfx_draw_text(x + 8, y + h - 18, prompt, FM_DIR_COLOR);
    } else {
        gfx_draw_text(x + 8, y + h - 18, fm_status, FM_MUTED);
    }
}

static void fm_go_parent(void)
{
    uint32_t length;
    if (strcmp(fm_path, "/") == 0) return;
    length = (uint32_t)strlen(fm_path);
    while (length > 1 && fm_path[length - 1] == '/')
        fm_path[--length] = '\0';
    while (length > 1 && fm_path[length - 1] != '/')
        fm_path[--length] = '\0';
    if (length > 1) fm_path[length - 1] = '\0';
    if (!fm_path[0]) strcpy(fm_path, "/");
    fm_refresh();
}

static int fm_has_extension(const char *name, const char *extension)
{
    size_t name_length, extension_length;
    if (!name || !extension) return 0;
    name_length = strlen(name);
    extension_length = strlen(extension);
    if (name_length <= extension_length) return 0;
    name += name_length - extension_length;
    while (*extension) {
        char a = *name++;
        char b = *extension++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static int fm_is_image_file(const char *name)
{
    return fm_has_extension(name, ".png") ||
           fm_has_extension(name, ".jpg") ||
           fm_has_extension(name, ".jpeg");
}

static void fm_open_selected(void)
{
    char target[FM_PATH_SIZE];
    struct FmEntry *entry;
    if (fm_selected < 0 || fm_selected >= fm_entry_count) return;
    entry = &fm_entries[fm_selected];
    if (fm_append_path(target, fm_path, entry->name) != 0) {
        strcpy(fm_status, "Path is too long");
        fm_invalidate();
        return;
    }

    if (entry->type == TYPE_DIR) {
        strcpy(fm_path, target);
        fm_refresh();
    } else if (fm_is_image_file(entry->name)) {
        int result = exec_elf("/usr/bin/imgview", target);
        if (result == 0) strcpy(fm_status, "Image viewer finished");
        else strcpy(fm_status, "Cannot open image (build imgview first)");
        fm_invalidate();
    } else {
        uint8_t magic[4];
        int fd = open(target, O_RDONLY);
        ssize_t got = fd >= 0 ? read(fd, magic, sizeof(magic)) : -1;
        if (fd >= 0) close(fd);

        if (got == 4 && magic[0] == 0x7Fu && magic[1] == 'E' &&
            magic[2] == 'L' && magic[3] == 'F') {
            int result = exec_elf(target, "");
            if (result == 0) strcpy(fm_status, "Program finished");
            else strcpy(fm_status, "Program returned an error");
            fm_invalidate();
        } else {
            run(target);
        }
    }
}

static void fm_create_finish(void)
{
    char target[FM_PATH_SIZE];
    int result;
    if (!fm_create_length) {
        fm_create_mode = 0;
        strcpy(fm_status, "Create cancelled");
        fm_invalidate();
        return;
    }
    fm_create_name[fm_create_length] = '\0';
    if (fm_append_path(target, fm_path, fm_create_name) != 0) {
        strcpy(fm_status, "Name is too long");
        fm_create_mode = 0;
        fm_invalidate();
        return;
    }

    result = fm_create_mode == 1 ? ips_create_file(target) : ips_mkdir(target);
    fm_create_mode = 0;
    if (result == 0) {
        strcpy(fm_status, "Created successfully");
        fm_refresh();
    } else {
        strcpy(fm_status, "Create failed (name exists or invalid)");
        fm_invalidate();
    }
}

static void fm_key_event(Window_t *window, int key)
{
    if (!window || window != fm_window || window->closed) return;

    if (fm_create_mode) {
        if (key == KEY_ESC) {
            fm_create_mode = 0;
            strcpy(fm_status, "Create cancelled");
        } else if (key == KEY_ENTER || key == '\n') {
            fm_create_finish();
            return;
        } else if (key == KEY_BACKSPACE || key == '\b') {
            if (fm_create_length > 0)
                fm_create_name[--fm_create_length] = '\0';
        } else if (key >= 32 && key <= 126 && fm_create_length < (int)IPSFS_NAME_MAX - 1) {
            fm_create_name[fm_create_length++] = (char)key;
            fm_create_name[fm_create_length] = '\0';
        }
        fm_invalidate();
        return;
    }

    if (key == KEY_ESC) {
        wm_destroy(fm_window);
        fm_window = 0;
        return;
    }
    if (key == KEY_UP) {
        if (fm_selected > 0) --fm_selected;
    } else if (key == KEY_DOWN) {
        if (fm_selected + 1 < fm_entry_count) ++fm_selected;
    } else if (key == KEY_ENTER || key == '\n') {
        fm_open_selected();
        return;
    } else if (key == KEY_BACKSPACE || key == '\b') {
        fm_go_parent();
        return;
    } else if (key == KEY_F5) {
        fm_refresh();
        return;
    } else if (key == 'n' || key == 'N') {
        fm_create_mode = 1;
        fm_create_length = 0;
        fm_create_name[0] = '\0';
    } else if (key == 'd' || key == 'D') {
        fm_create_mode = 2;
        fm_create_length = 0;
        fm_create_name[0] = '\0';
    }

    if (fm_window && fm_selected >= 0) {
        int visible_rows = (fm_window->h - 23 - FM_LIST_TOP - 28) / FM_ROW_HEIGHT;
        if (visible_rows < 1) visible_rows = 1;
        if (fm_selected < fm_scroll) fm_scroll = fm_selected;
        else if (fm_selected >= fm_scroll + visible_rows)
            fm_scroll = fm_selected - visible_rows + 1;
    }
    fm_invalidate();
}

static void fm_mouse_event(Window_t *window, int client_x, int client_y, int buttons)
{
    int row;
    int visible_rows;
    (void)buttons;
    if (!window || window != fm_window || window->closed) return;

    if (client_y >= 0 && client_y < 26) {
        if (client_x < 58) fm_go_parent();
        else if (client_x < 158) {
            fm_create_mode = 1;
            fm_create_length = 0;
            fm_create_name[0] = '\0';
            fm_invalidate();
        } else if (client_x < 258) {
            fm_create_mode = 2;
            fm_create_length = 0;
            fm_create_name[0] = '\0';
            fm_invalidate();
        } else fm_refresh();
        return;
    }

    if (client_y < FM_LIST_TOP) return;
    visible_rows = (window->h - 23 - FM_LIST_TOP - 28) / FM_ROW_HEIGHT;
    if (visible_rows <= 0) return;
    row = (client_y - FM_LIST_TOP) / FM_ROW_HEIGHT;
    if (row >= 0 && row < visible_rows) {
        row += fm_scroll;
        if (row < fm_entry_count) {
            fm_selected = row;
            fm_invalidate();
        }
    }
}

void file_manager_open_at(const char *path)
{
    int sw, sh, ww, wh;
    uint8_t type = TYPE_DIR;
    uint32_t path_length = 0;

    if (!path || !path[0]) path = "/";
    while (path[path_length] && path_length < FM_PATH_SIZE - 1)
        ++path_length;
    if (path[path_length]) {
        strcpy(fm_status, "Path is too long");
        path = "/";
    }

    if (ips_stat_path(path, &type, NULL) != 0 || type != TYPE_DIR) {
        strcpy(fm_status, "Directory not found");
        path = "/";
    }

    memcpy(fm_path, path, strlen(path) + 1u);

    if (fm_window && fm_window->closed) {
        wm_destroy(fm_window);
        fm_window = 0;
    }
    if (fm_window && !fm_window->closed) {
        fm_refresh();
        if (fm_window->minimized) wm_show(fm_window);
        else wm_focus(fm_window);
        return;
    }

    sw = (int)gfx_width();
    sh = (int)gfx_height();
    ww = sw > 1000 ? 760 : sw - 40;
    wh = sh > 700 ? 560 : sh - 60;
    if (ww < 320) ww = sw;
    if (wh < 240) wh = sh - 34;
    fm_window = wm_create((sw - ww) / 2, (sh - wh - 34) / 2,
                          ww, wh, "IPSOS File Manager", 1);
    if (!fm_window) return;
    wm_set_renderer(fm_window, fm_render);
    wm_set_input_handlers(fm_window, fm_key_event, fm_mouse_event);
    fm_create_mode = 0;
    fm_refresh();
    wm_focus(fm_window);
    fm_invalidate();
}

void file_manager_open(void)
{
    file_manager_open_at("/");
}

void file_manager_poll(void)
{
    if (fm_window && fm_window->closed) {
        wm_destroy(fm_window);
        fm_window = 0;
    }
}
