#include "terminal.h"
#include "../../tcc/tcc_port.h"
#include "../make/make.h"
#include "../../include/exec.h"
#include "../../include/gfx.h"
#include "../../include/unistd.h"
#include "../../include/task.h"
#include "../../include/io.h"
#include "../file_manager/file_manager.h"
#include "../../include/net.h"
#include "../../include/rtl8139.h"
#include "../edit/edit.h"
#include <stdint.h>

#define TERM_MAX_COLS 160
#define TERM_MAX_ROWS 50
#define TERM_SESSION_COUNT 4
#define TERM_BACKGROUND 0x00101010u

typedef struct {
    char character;
    uint32_t color;
} TerminalCell;

typedef struct TerminalSession {
    int used;
    Window_t *window;
    TerminalCell cells[TERM_MAX_COLS * TERM_MAX_ROWS];
    int cols;
    int rows;
    int cursor_x;
    int cursor_y;
    int width;
    int height;
    char cwd[256];
    char command[256];
    int command_length;
} TerminalSession;

static TerminalSession terminal_sessions[TERM_SESSION_COUNT];
static TerminalSession *active_session;
static TerminalCell *terminal_cells;
static int terminal_cols;
static int terminal_rows;
static int gui_mode;
static int terminal_initialized;
static char cwd[256] = "/";

int win_x = 0;
int win_y = 0;
int win_w = 1024;
int win_h = 768;
int term_x = 0;
int term_y = 0;
static Window_t *terminal_window = 0;

static void term_reboot_system(void)
{
    struct {
        uint16_t limit;
        uint32_t base;
    } __attribute__((packed)) empty_idt = { 0, 0 };
    
    uint32_t timeout = 1000000u;
    
    __asm__ volatile ("cli" ::: "memory");    
    
    while((inb(0x64u) & 0x02u) != 0u && timeout != 0u)
        --timeout;
    
    if (timeout != 0u) {
        outb(0x64u, 0xFEu);
        
        for (volatile uint32_t delay = 0; delay < 1000000u; ++delay) {}  
    }    
    
    __asm__ volatile (
        "lidt %0\n\t"
        "int $0"
        :
        : "m" (empty_idt)
        : "memory"
    );
    
    for (;;) { __asm__ volatile ("cli; hlt"); }
}

static uint32_t terminal_irq_save(void);
static void terminal_irq_restore(uint32_t flags);
static void term_render_fullscreen(void);
static void term_init_console(void);
static void term_gui_enable(void);
static void term_gui_disable(void);
static int term_create_new_session(void);
static void term_activate_session(TerminalSession *session);
static void term_set_window_geometry(TerminalSession *session);

static TerminalSession *term_find_session_by_window(Window_t *window)
{
    for (int i = 0; i < TERM_SESSION_COUNT; ++i)
        if (terminal_sessions[i].used && terminal_sessions[i].window == window)
            return &terminal_sessions[i];
    return 0;
}

static void term_save_active_session(void)
{
    if (!active_session) return;
    active_session->cursor_x = term_x;
    active_session->cursor_y = term_y;
    active_session->width = win_w;
    active_session->height = win_h;
    active_session->cols = terminal_cols;
    active_session->rows = terminal_rows;
    strcpy(active_session->cwd, cwd);
}

static void term_activate_session(TerminalSession *session)
{
    if (!session || !session->used) return;
    if (active_session && active_session != session)
        term_save_active_session();

    active_session = session;
    terminal_cells = session->cells;
    terminal_window = session->window;
    terminal_cols = session->cols;
    terminal_rows = session->rows;
    term_x = session->cursor_x;
    term_y = session->cursor_y;
    win_w = session->width;
    win_h = session->height;
    strcpy(cwd, session->cwd);
    (void)chdir(cwd);
    if (terminal_window) {
        win_x = terminal_window->x + 1;
        win_y = terminal_window->y + 22;
    } else {
        win_x = 0;
        win_y = 0;
    }
}

static void term_session_init(TerminalSession *session)
{
    int cols = (int)gfx_width() / 8;
    int rows = (int)gfx_height() / 16;
    memset(session, 0, sizeof(*session));
    session->used = 1;
    strcpy(session->cwd, "/");
    if (cols > TERM_MAX_COLS) cols = TERM_MAX_COLS;
    if (rows > TERM_MAX_ROWS) rows = TERM_MAX_ROWS;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    session->cols = cols;
    session->rows = rows;
    session->width = cols * 8;
    session->height = rows * 16;
    for (int i = 0; i < TERM_MAX_COLS * TERM_MAX_ROWS; ++i) {
        session->cells[i].character = ' ';
        session->cells[i].color = 0x00FFFFFFu;
    }
}

static void term_invalidate_client(void)
{
    if (gui_mode) {
        if (terminal_window)
            desktop_invalidate_rect(terminal_window->x + 1, terminal_window->y + 22,
                                    terminal_window->w - 2, terminal_window->h - 23);
        return;
    }
    term_render_fullscreen();
}

static void term_invalidate_cell(int x, int y)
{
    if (gui_mode) {
        if (terminal_window)
            desktop_invalidate_rect(terminal_window->x + 1 + x, terminal_window->y + 22 + y, 8, 16);
        return;
    }
    if (terminal_cells && x >= 0 && y >= 0) {
        int col = x / 8, row = y / 16;
        if (col < terminal_cols && row < terminal_rows) {
            TerminalCell *cell = &terminal_cells[row * TERM_MAX_COLS + col];
            gfx_draw_char_bg(x, y, cell->character, cell->color, TERM_BACKGROUND);
            gfx_present();
        }
    }
}

static void term_redraw_window(Window_t *window) {
    TerminalSession *session = term_find_session_by_window(window);
    int cols, rows, origin_x, origin_y;
    int clip_x, clip_y, clip_w, clip_h;
    int first_col, last_col, first_row, last_row;

    if (!window || !session) return;
    term_set_window_geometry(session);
    cols = session->cols;
    rows = session->rows;
    if (cols <= 0 || rows <= 0) return;

    origin_x = window->x + 1;
    origin_y = window->y + 22;
    gfx_get_clip(&clip_x, &clip_y, &clip_w, &clip_h);
    gfx_draw_rect(origin_x, origin_y, cols * 8, rows * 16, TERM_BACKGROUND);

    first_col = (clip_x - origin_x) / 8;
    first_row = (clip_y - origin_y) / 16;
    last_col = (clip_x + clip_w - origin_x + 7) / 8;
    last_row = (clip_y + clip_h - origin_y + 15) / 16;
    if (first_col < 0) first_col = 0;
    if (first_row < 0) first_row = 0;
    if (last_col > cols) last_col = cols;
    if (last_row > rows) last_row = rows;

    for (int row = first_row; row < last_row; ++row) {
        for (int col = first_col; col < last_col; ++col) {
            TerminalCell *cell = &session->cells[row * TERM_MAX_COLS + col];
            uint32_t flags = terminal_irq_save();
            char character = cell->character;
            uint32_t color = cell->color;
            terminal_irq_restore(flags);
            if (character != ' ' && character != 0)
                gfx_draw_char(origin_x + col * 8, origin_y + row * 16, character, color);
        }
    }
}

static uint32_t terminal_irq_save(void) {
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void terminal_irq_restore(uint32_t flags) {
    if (flags & 0x200u)
        __asm__ volatile("sti" : : : "memory");
}

typedef int (*program_main_t)(void);
int run_binary(const char *path) {
    static uint8_t binary_buffer[BLOCK_SIZE * DIRECT_BLOCKS];
    uint32_t binary_size = 0;

    if (!path) return -1;

    if (read_file(path, (char *)binary_buffer, sizeof(binary_buffer), &binary_size) != 0) {
        term_print("RUN: cannot read file\n");
        return -1;
    }
    if (binary_size < 8) {
        term_print("RUN: file too small\n");
        return -1;
    }

    uint32_t code_size = *(uint32_t*)(binary_buffer + 0);
    uint32_t data_size = *(uint32_t*)(binary_buffer + 4);
    if (code_size < 6u || code_size > binary_size - 8u ||
        data_size > binary_size - 8u - code_size) {
        term_print("RUN: invalid binary layout\n");
        return -1;
    }

    uint8_t* code = binary_buffer + 8;
    uint8_t* data = binary_buffer + 8 + code_size;

    for (uint32_t i = 0; i < code_size - 5; i++) {
        if (code[i] == 0xE8) { 
            int32_t rel = (int32_t)((uint32_t)term_print - (uint32_t)(code + i + 5));
            code[i+1] = (rel >> 0) & 0xFF;
            code[i+2] = (rel >> 8) & 0xFF;
            code[i+3] = (rel >> 16) & 0xFF;
            code[i+4] = (rel >> 24) & 0xFF;
        }
    }

    for (uint32_t i = 0; i < code_size - 5; i++) {
        if (code[i] == 0x68) { 
            uint32_t str_offset = code[i+1] | (code[i+2] << 8) | (code[i+3] << 16) | (code[i+4] << 24);
            
            uint32_t str_addr = (uint32_t)data + str_offset; 
            
            code[i+1] = (str_addr >> 0) & 0xFF;
            code[i+2] = (str_addr >> 8) & 0xFF;
            code[i+3] = (str_addr >> 16) & 0xFF;
            code[i+4] = (str_addr >> 24) & 0xFF;
        }
    }

    typedef int (*binary_main_t)(void);
    binary_main_t program = (binary_main_t)(uintptr_t)code;
    
    int result = program();
    
    return result;
}

void build_path(char* out, const char* arg) {
    if (arg[0] == '/') {
        strcpy(out, arg);
    } 
    else {
        strcpy(out, cwd);
        if (out[1] != '\0') { 
            strcat(out, "/");
        }
        strcat(out, arg);
    }
}

static void term_scroll_up(void) {
    uint32_t flags;

    if (!terminal_cells || terminal_rows <= 0 || terminal_cols <= 0) {
        term_y = 0;
        return;
    }

    flags = terminal_irq_save();
    for (int row = 0; row < terminal_rows - 1; ++row) {
        for (int col = 0; col < terminal_cols; ++col)
            terminal_cells[row * TERM_MAX_COLS + col] =
                terminal_cells[(row + 1) * TERM_MAX_COLS + col];
    }

    for (int col = 0; col < terminal_cols; ++col) {
        TerminalCell *cell = &terminal_cells[(terminal_rows - 1) * TERM_MAX_COLS + col];
        cell->character = ' ';
        cell->color = 0x00FFFFFFu;
    }

    term_y = (terminal_rows - 1) * 16;
    terminal_irq_restore(flags);
}

static int term_new_line(void) {
    term_x = 0;
    term_y += 16;

    if (term_y + 16 > win_h) {
        term_scroll_up();
        return 1;
    }
    return 0;
}

static void term_draw_cell(int x, int y, char c, uint32_t color) {
    int col = x / 8;
    int row = y / 16;

    if (!terminal_cells || col < 0 || col >= terminal_cols || row < 0 || row >= terminal_rows)
        return;

    uint32_t flags = terminal_irq_save();
    terminal_cells[row * TERM_MAX_COLS + col].color = color;
    terminal_cells[row * TERM_MAX_COLS + col].character = c;
    terminal_irq_restore(flags);
}

static void term_clear_cell(int x, int y) {
    int col = x / 8;
    int row = y / 16;

    if (!terminal_cells || col < 0 || col >= terminal_cols || row < 0 || row >= terminal_rows)
        return;

    uint32_t flags = terminal_irq_save();
    terminal_cells[row * TERM_MAX_COLS + col].character = ' ';
    terminal_cells[row * TERM_MAX_COLS + col].color = 0x00FFFFFFu;
    terminal_irq_restore(flags);
}

void term_clear(void) {
    uint32_t flags;
    if (!terminal_cells) return;
    flags = terminal_irq_save();

    for (int i = 0; i < TERM_MAX_COLS * TERM_MAX_ROWS; ++i) {
        terminal_cells[i].character = ' ';
        terminal_cells[i].color = 0x00FFFFFFu;
    }

    term_x = 0;
    term_y = 0;
    terminal_irq_restore(flags);
    term_invalidate_client();
}

static void term_render_fullscreen(void)
{
    if (!terminal_cells || gui_mode) return;
    gfx_clear(TERM_BACKGROUND);
    for (int row = 0; row < terminal_rows; ++row) {
        for (int col = 0; col < terminal_cols; ++col) {
            TerminalCell *cell = &terminal_cells[row * TERM_MAX_COLS + col];
            if (cell->character != ' ' && cell->character != 0)
                gfx_draw_char( col * 8, row * 16, cell->character, cell->color);
        }
    }
    gfx_present();
}

static void term_init_console(void)
{
    if (terminal_initialized) return;
    term_session_init(&terminal_sessions[0]);
    /* Keep a real pointer to the first session.  Assigning integer zero here
       made term_activate_session() return immediately and left all terminal
       buffers unbound, which resulted in a blank screen at boot. */
    active_session = &terminal_sessions[0];
    terminal_initialized = 1;
    gui_mode = 0;
    term_activate_session(active_session);
    term_x = term_y = 0;
    term_render_fullscreen();
}

static void term_set_window_geometry(TerminalSession *session)
{
    int cols, rows;
    if (!session || !session->window) return;

    cols = (session->window->w - 2) / 8;
    rows = (session->window->h - 23) / 16;
    if (cols > TERM_MAX_COLS) cols = TERM_MAX_COLS;
    if (rows > TERM_MAX_ROWS) rows = TERM_MAX_ROWS;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;

    /* Cell rows use TERM_MAX_COLS as a fixed stride. Changing the visible
       geometry therefore changes the viewport without moving stored cells. */
    session->cols = cols;
    session->rows = rows;
    session->width = cols * 8;
    session->height = rows * 16;
    if (session->cursor_x >= session->width)
        session->cursor_x = session->width - 8;
    if (session->cursor_y >= session->height)
        session->cursor_y = session->height - 16;

    if (session == active_session) {
        /*
         * Geometry is recalculated during window redraws.  Do not restore the
         * cursor from session->cursor_x/y here: those fields are a saved copy
         * used when switching sessions, while term_x/term_y are the live
         * cursor.  Restoring the saved copy on every redraw made every typed
         * character overwrite the first cell in GUI mode.
         */
        terminal_cols = session->cols;
        terminal_rows = session->rows;
        win_w = session->width;
        win_h = session->height;

        if (term_x < 0) term_x = 0;
        if (term_y < 0) term_y = 0;
        if (term_x >= win_w) term_x = win_w - 8;
        if (term_y >= win_h) term_y = win_h - 16;

        /* Keep the saved snapshot in step with the live cursor. */
        session->cursor_x = term_x;
        session->cursor_y = term_y;
    } else {
        if (session->cursor_x < 0) session->cursor_x = 0;
        if (session->cursor_y < 0) session->cursor_y = 0;
        if (session->cursor_x >= session->width)
            session->cursor_x = session->width - 8;
        if (session->cursor_y >= session->height)
            session->cursor_y = session->height - 16;
    }
}

static void term_make_window(TerminalSession *session)
{
    int sw = (int)gfx_width(), sh = (int)gfx_height();
    int ww = sw > 1000 ? 900 : sw - 40;
    int wh = sh > 700 ? 620 : sh - 60;
    if (!session || session->window) return;
    if (ww < 320) ww = sw;
    if (wh < 240) wh = sh;
    session->window = wm_create((sw - ww) / 2, (sh - wh) / 2,
                                ww, wh, "TERMINAL", 1);
    if (!session->window) return;
    term_set_window_geometry(session);
    wm_set_renderer(session->window, term_redraw_window);
    if (session == active_session) term_activate_session(session);
}

static void term_gui_enable(void)
{
    term_init_console();
    if (!gui_mode) {
        gui_mode = 1;
        desktop_run();
    }
    for (int i = 0; i < TERM_SESSION_COUNT; ++i) {
        TerminalSession *session = &terminal_sessions[i];
        if (session->used && session->window && session->window->closed) {
            wm_destroy(session->window);
            session->window = 0;
            if (session != active_session)
                session->used = 0;
        }
        if (session->used && session->window) {
            term_set_window_geometry(session);
            wm_show(session->window);
        }
    }
    if (active_session && !active_session->window)
        term_make_window(active_session);
    if (active_session) {
        term_save_active_session();
        term_activate_session(active_session);
    }
    terminal_window = active_session ? active_session->window : 0;
    if (terminal_window) wm_focus(terminal_window);
    term_clear();
    desktop_invalidate();
}

static void term_gui_disable(void)
{
    term_init_console();
    if (!gui_mode) {
        term_render_fullscreen();
        return;
    }
    for (int i = 0; i < TERM_SESSION_COUNT; ++i) {
        if (terminal_sessions[i].used && terminal_sessions[i].window)
            wm_hide(terminal_sessions[i].window);
    }
    gui_mode = 0;
    desktop_suspend();
    term_activate_session(active_session);
    terminal_cols = (int)gfx_width() / 8;
    terminal_rows = (int)gfx_height() / 16;
    if (terminal_cols > TERM_MAX_COLS) terminal_cols = TERM_MAX_COLS;
    if (terminal_rows > TERM_MAX_ROWS) terminal_rows = TERM_MAX_ROWS;
    win_w = terminal_cols * 8;
    win_h = terminal_rows * 16;
    if (term_x >= win_w) term_x = win_w - 8;
    if (term_y >= win_h) term_y = win_h - 16;
    terminal_window = 0;
    term_save_active_session();
    term_render_fullscreen();
}

static int term_create_new_session(void)
{
    TerminalSession *session = 0;
    term_init_console();
    if (!gui_mode) term_gui_enable();
    for (int i = 0; i < TERM_SESSION_COUNT; ++i) {
        if (!terminal_sessions[i].used ||
            (terminal_sessions[i].window && terminal_sessions[i].window->closed)) {
            session = &terminal_sessions[i];
            break;
        }
    }
    if (!session) {
        term_print("terminal: session limit reached\n");
        return -1;
    }
    if (session->used && session->window && session->window->closed)
        wm_destroy(session->window);
    term_session_init(session);
    term_save_active_session();
    term_make_window(session);
    if (!session->window) {
        session->used = 0;
        term_print("terminal: cannot create window\n");
        return -1;
    }
    term_activate_session(session);
    term_print("IPSOS terminal: new session\n");
    return 0;
}

void term_print_char(char c) {
    int cell_x, cell_y;
    if (c == '\b') {
        if (term_x >= 8) {
            term_x -= 8;
        } else if (term_y >= 16) {
            term_y -= 16;
            term_x = win_w - 8;
        } else {
            return;
        }
        term_clear_cell(term_x, term_y);
        term_invalidate_cell(term_x, term_y);
        return;
    }

    if (c == '\n') {
        if (term_new_line()) term_invalidate_client();
        return;
    }

    cell_x = term_x;
    cell_y = term_y;
    term_draw_cell(cell_x, cell_y, c, 0x00FFFFFFu);
    term_x += 8;
    if (term_x >= win_w && term_new_line())
        term_invalidate_client();
    else
        term_invalidate_cell(cell_x, cell_y);
}

void term_print_char_cl(char c, uint32_t color) {
    int cell_x, cell_y;
    if (c == '\b') {
        if (term_x >= 8) {
            term_x -= 8;
        } else if (term_y >= 16) {
            term_y -= 16;
            term_x = win_w - 8;
        } else {
            return;
        }
        term_clear_cell(term_x, term_y);
        term_invalidate_cell(term_x, term_y);
        return;
    }

    if (c == '\n') {
        if (term_new_line()) term_invalidate_client();
        return;
    }

    cell_x = term_x;
    cell_y = term_y;
    term_draw_cell(cell_x, cell_y, c, color);
    term_x += 8;
    if (term_x >= win_w && term_new_line())
        term_invalidate_client();
    else
        term_invalidate_cell(cell_x, cell_y);
}

void term_print_cl(const char *str, uint32_t color) {
    while (*str)
        term_print_char_cl(*str++, color);
}

void term_print(const char *str) {
    while (*str)
        term_print_char(*str++);
}

void term_parse_command(char* cmd, char** command, char** args) {
    *command = cmd;
    *args = 0;

    int i = 0;
    while (cmd[i] != '\0') {
        if (cmd[i] == ' ') {
            cmd[i] = '\0';
            *args = &cmd[i + 1];
            break;
        }
        i++;
    }
}

void shell_cd(const char* arg) {
    char new_path[256];

    if (!arg || !*arg)
        return;

    if (strcmp(arg, "..") == 0) {
        strcpy(new_path, cwd);
        if (new_path[1] == '\0')
            return;
        int i = strlen(new_path) - 1;
        while (i > 0 && new_path[i] != '/')
            --i;
        if (i == 0)
            new_path[1] = '\0';
        else
            new_path[i] = '\0';
    } else if (strcmp(arg, ".") == 0) {
        strcpy(new_path, cwd);
    } else {
        build_path(new_path, arg);
    }

    if (chdir(new_path) == 0)
        getcwd(cwd, sizeof(cwd));
    else
        term_print("cd: directory not found\n");
}


static int term_is_builtin_command(const char *name)
{
    static const char *builtins[] = {
        "gui", "guioff", "terminal", "files", "fm",
        "help", "make", "ipscc", "tcc", "irun",
        "pwd", "echo", "about", "clear", "cls", "run",
        "ls", "cat", "cd", "write", "rm", "edit",
        "touch", "mkdir", "reboot"
    };

    for (unsigned int i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i) {
        if (strcmp(name, builtins[i]) == 0)
            return 1;
    }

    return 0;
}

void term_execute(const char *cmd) {
    uint8_t buf[512];
    char* command;
    char* args;

    term_parse_command((char*)cmd, &command, &args);

    if (strcmp(command, "gui") == 0) {
        term_gui_enable();
        return;
    }
    if (strcmp(command, "reboot") == 0) {
        term_print("Rebooting IPSOS...\n");
        term_reboot_system();
        return;
    }
    if (strcmp(command, "guioff") == 0) {
        term_gui_disable();
        return;
    }
    if (strcmp(command, "terminal") == 0) {
        term_create_new_session();
        return;
    }
    if (strcmp(command, "files") == 0 || strcmp(command, "fm") == 0) {
        if (!gui_mode) term_gui_enable();
        file_manager_open();
        return;
    }
    if (strcmp(command, "browser") == 0 || strcmp(command, "web") == 0) {
        if (!gui_mode) term_gui_enable();
        if (exec_elf("/usr/bin/browser", "") < 0)
            term_print("browser: executable not found or invalid; run 'make browser' first\n");
        return;
    }
    if (strcmp(command, "net") == 0) {
        uint8_t ip[4];
        uint8_t mac[6];
        rtl8139_stats_t stats;
        rtl8139_get_stats(&stats);
        if (!rtl8139_is_ready()) {
            term_print("Network: RTL8139 is unavailable; init error=");
            term_print_int(rtl8139_last_error());
            term_print("\nCheck that QEMU has -device rtl8139,netdev=ipsosnet.\n");
            return;
        }
        if (!net_is_service_running()) {
            term_print("Network: RTL8139 is active, but the network service task is not running\n");
            term_print("TX packets/errors/timeouts: ");
            term_print_int((int)stats.tx_packets); term_print("/");
            term_print_int((int)stats.tx_errors); term_print("/");
            term_print_int((int)stats.tx_timeouts); term_print("\nRX packets/errors/dropped: ");
            term_print_int((int)stats.rx_packets); term_print("/");
            term_print_int((int)stats.rx_errors); term_print("/");
            term_print_int((int)stats.rx_dropped); term_print("\n");
            return;
        }
        if (!net_is_ready()) {
            term_print("Network: RTL8139 is active, waiting for DHCP/configuration\n");
            term_print("TX packets/errors/timeouts: ");
            term_print_int((int)stats.tx_packets); term_print("/");
            term_print_int((int)stats.tx_errors); term_print("/");
            term_print_int((int)stats.tx_timeouts); term_print("\nRX packets/errors/dropped: ");
            term_print_int((int)stats.rx_packets); term_print("/");
            term_print_int((int)stats.rx_errors); term_print("/");
            term_print_int((int)stats.rx_dropped); term_print("\n");
            return;
        }
        net_get_ipv4(ip);
        net_get_mac(mac);
        term_print("Network: configured\nIPv4: ");
        term_print_int(ip[0]); term_print_char('.');
        term_print_int(ip[1]); term_print_char('.');
        term_print_int(ip[2]); term_print_char('.');
        term_print_int(ip[3]); term_print("\nMAC: ");
        for (int i = 0; i < 6; ++i) {
            static const char hex[] = "0123456789ABCDEF";
            term_print_char(hex[(mac[i] >> 4) & 0x0F]);
            term_print_char(hex[mac[i] & 0x0F]);
            if (i != 5) term_print_char(':');
        }
        term_print("\nTX packets/errors/timeouts: ");
        term_print_int((int)stats.tx_packets); term_print("/");
        term_print_int((int)stats.tx_errors); term_print("/");
        term_print_int((int)stats.tx_timeouts); term_print("\nRX packets/errors/dropped: ");
        term_print_int((int)stats.rx_packets); term_print("/");
        term_print_int((int)stats.rx_errors); term_print("/");
        term_print_int((int)stats.rx_dropped); term_print("\n");
        return;
    }
    if (strcmp(command, "ping") == 0) {
        uint32_t rtt = 0;
        if (!args || !*args) {
            term_print("Usage: ping <IPv4 address>\n");
        } else {
            int ping_result = net_ping(args, 1500u, &rtt);
            if (ping_result == 0) {
                term_print("Reply from "); term_print(args);
                term_print(": time="); term_print_int((int)rtt); term_print(" ms\n");
            } else if (ping_result == -2) {
                term_print("Request timed out\n");
            } else {
                term_print("Ping failed: check network configuration and address\n");
            }
        }
        return;
    }

    if (strcmp(command, "help") == 0) {
       term_print("Commands aviable: \n");
       term_print("help - shows all comands\n");
       term_print("about - shows info about OS\n");
       term_print("clear - clear the screen\n");
       term_print("cd <path> - change working directory\n");
       term_print("ls [path] - show directory");
       term_print("cat <file> - show file");
       term_print("touch <file> - create empty file");
       term_print("run - BETA (interpreteter)");
       term_print("write <file> <contain> - write contain to file");
       term_print("pwd - show absolute working path");
       term_print("echo - echo, just echo\n");
       term_print("tcc <source.c> [-o output] - compile C\n");
       term_print("./program - run executable\n");
       term_print("command [args] - run program from /usr/bin\n");
       term_print("gui - enter graphical desktop\n");
       term_print("guioff - return to fullscreen terminal\n");
       term_print("terminal - open a new terminal session window\n");
       term_print("files / fm - open the file manager\n");
       term_print("browser / web - open IPSOS Browser\n");
       term_print("net - show network configuration\n");
       term_print("ping <IPv4> - send an ICMP echo request\n");
       term_print("get <http://URL> <destination> - download a file over HTTP\n");
       term_print("make [clean|all|install|browser|get|apps|setup|list] - build kernel or install userland apps\n");
       term_print("reboot - restart IPSOS \n");
    }
    if (strcmp(command, "make") == 0) {
        if (ips_make_command(args) != 0)
            term_print("make: failed\n");
        return;
    }
    if (strcmp(command, "ipscc") == 0) {
        cmd_ipscc(args);
    }
    if (strcmp(command, "tcc") == 0) {
        if (!args || !*args) {
            term_print("Usage: tcc input.c [-o output] [other.c]\n");
        } else if (ips_tcc_compile(args) < 0) {
            term_print("TCC: failed\n");
        }
    }
    if (strcmp(command, "irun") == 0) {
        char target_path[256];
        build_path(target_path, args);
        int result = run_binary(target_path);
        if (result != 0) {
            term_print_int(result);
            term_print("\n");
        }
    }
    if (strcmp(command, "pwd") == 0) {
        term_print(cwd);
        term_print("\n");
    }
    if (strcmp(command, "echo") == 0) {
        term_print(args);
        term_print("\n");
    }
    if (strcmp(command, "about") == 0) {
       term_print("OS - IPSOS, hello everyone! \n");
    }
    if (strcmp(command, "clear") == 0) {
        term_clear();
    } 
    if (strcmp(command, "cls") == 0) {
        term_clear();
    }
    if (strcmp(command, "run") == 0) {
        int pc = 0;
        char stack[100];
        bool run = true;
        int cursor = 0;

        while (run) {
            uint8_t opcode = buf[pc++];

            switch (opcode) { // PUSH (push value to stack)
                case 0x01: {
                    stack[cursor] = buf[pc++];
                    cursor++;
                    break;
                }

                case 0x30: { //term_printC (print an char)
                    char value = stack[cursor - 1];
                   term_print_char(value);
                    break;
                }

                case 0xFF: { // HLT (stop run programm)
                    run = false;
                    break;
                }

                case 0x00: {
                    break;
                }
                
                default: {
                   term_print("FATAL RPOGRAM ERROR \n");
                    run = false;
                    break;
                }
            }
        }
    }
    if (strcmp(command, "ls") == 0) {
        char buf[IPSFS_LIST_BUFFER_SIZE];
        char target_path[256];
        size_t arg_len = args ? strlen(args) : 0;
        size_t cwd_len = strlen(cwd);
        size_t prefix_len = (arg_len && args[0] != '/')
            ? cwd_len + (cwd_len > 1 ? 1u : 0u)
            : 0u;
        int result;

        if (prefix_len + arg_len >= sizeof(target_path)) {
            term_print("ls: path too long\n");
        } else {
            if (!arg_len)
                strcpy(target_path, cwd);
            else
                build_path(target_path, args);

            result = list_ex(buf, target_path, sizeof(buf));
            if (result < 0) {
                term_print("ls: cannot read directory\n");
            } else {
                term_print(buf);
            }
        }
    }
    if (strcmp(command, "cat") == 0) {
        char buf[8192];
        uint32_t size = 0;
        char target_path[256];

        build_path(target_path, args);
        if (read_file(target_path, buf, sizeof(buf) - 1, &size) == 0) {
            buf[size] = '\0';
            term_print(buf);
            term_print("\n");
        } else {
            term_print("ERROR\n");
        }
    }
    if (strcmp(command, "cd") == 0) {
        shell_cd(args);
    }
    if (strcmp(command, "write") == 0) {
        if (args == 0) {
           term_print("Usage: write <file> <text>\n");
            return;
        }

        char* filename = args;
        char* text = 0;

        int i = 0;
        while (args[i] != '\0') {
            if (args[i] == ' ') {
                args[i] = '\0';

                text = &args[i + 1];
                break;
            }
            i++;
        }

        if (filename != 0 && text != 0) {
            uint32_t len = 0;
            while (text[len] != '\0') {
                len++;
            }

            char target_path[256];

            build_path(target_path, args);
            int result = write_to_file(target_path, text);

            if (result >= 0) {
            } else {
                term_print("Error: Could not write file\n");
            }
        } else {
           term_print("Usage: write <file> <text>\n");
        }
    }
    if (strcmp(command, "rm") == 0) {
        if (args == 0) {
           term_print("Usage: del <file>\n");
            return;
        }
        
        char target_path[256];
        build_path(target_path, args);

        if (deleteEx(target_path) == 0) {
        } else {
           term_print("Unable to delete file\n");
        }
    }
    if (strcmp(command, "edit") == 0) {
        if (args == 0) {
           term_print("Usage: edit <file>\n");
            return;
        }
        
        char target_path[256];
        build_path(target_path, args);
        if (!gui_mode)
            term_gui_enable();
        run(target_path);
    }
    if (strcmp(command, "touch") == 0) {
        if (args == 0) {
           term_print("Usage: touch <filename>\n");
            return;
        }

        char target_path[256];

        build_path(target_path, args);
        if (create_file(target_path) == 0) {
        } else {
           term_print("Error: Unable to create file\n");
        }
    }
    if (strcmp(command, "mkdir") == 0) {
        if (args == 0) {
            term_print("Usage: mkdir <name>\n");
            return;
        }
        char target_path[256];

        build_path(target_path, args);
        if (mkdir(target_path) == 0) {
        }
    }
    /* Explicit paths keep their existing behavior. */
    if (command[0] == '.' && command[1] == '/') {
        char target_path[256];
        build_path(target_path, command + 2);
        int result = exec_elf(target_path, args);
        if (result < 0)
            term_print("EXEC: failed\n");
        return;
    }
    if (command[0] == '/') {
        char target_path[256];
        build_path(target_path, command);
        int result = exec_elf(target_path, args);
        if (result < 0)
            term_print("EXEC: failed\n");
        return;
    }

    /* Do not shadow IPSOS built-in commands with files in /usr/bin. */
    if (term_is_builtin_command(command))
        return;

    /* Search /usr/bin when the command has no explicit path. */
    {
        char target_path[256];
        uint8_t file_type = TYPE_FREE;
        size_t command_length = strlen(command);

        if (command_length + sizeof("/usr/bin/") > sizeof(target_path)) {
            term_print("Command name is too long\n");
            return;
        }

        strcpy(target_path, "/usr/bin/");
        strcat(target_path, command);

        if (ips_stat_path(target_path, &file_type, 0) != 0 ||
            file_type != TYPE_FILE) {
            term_print(command);
            term_print(": command not found\n");
            return;
        }

        if (exec_elf(target_path, args) < 0)
            term_print("EXEC: failed\n");
    }
}

void term_print_int(int n) {
    char buf[512];
    int i = 0;
    if (n == 0) { term_print_char('0');  return;}
    if (n < 0) { term_print_char('-'); n = -n; }
    while (n > 0) {
        buf[i++] = '0' + (n % 10);
        n /= 10;
    } while (i > 0) { term_print_char(buf[--i]); }
}

void set_up() {
    term_init_console();
    term_gui_enable();
    if (active_session && !active_session->window)
        term_make_window(active_session);
    terminal_window = active_session ? active_session->window : 0;
    if (active_session) term_activate_session(active_session);
}

static void term_print_prompt(void)
{
    char greeting[64];
    greeting[0] = '\0';
    strcpy(greeting, "IPSOS@");
    strcat(greeting, cwd);
    strcat(greeting, " $ ");
    term_print(greeting);
}

static void term_handle_session_key(TerminalSession *session, int key)
{
    if (!session || !session->used) return;
    if (session != active_session)
        term_activate_session(session);

    if (key == KEY_ENTER || key == '\n') {
        session->command[session->command_length] = '\0';
        term_print("\n");
        session->command_length = 0;
        term_execute(session->command);
        term_print_prompt();
    } else if (key == KEY_BACKSPACE || key == '\b') {
        if (session->command_length > 0) {
            --session->command_length;
            term_print_char('\b');
        }
    } else if (key >= 32 && key <= 126) {
        if (session->command_length < 255) {
            session->command[session->command_length++] = (char)key;
            term_print_char((char)key);
        }
    }
}

void term_run(void)
{
    term_init_console();
    term_render_fullscreen();
    term_print("IPSOS x86 / QEMU console\nType 'help' for commands.\n");
    term_print_prompt();

    for (;;) {
        int key = get_key();

        if (gui_mode) {
            Window_t *focused = wm_get_focused_window();
            TerminalSession *focused_session = term_find_session_by_window(focused);

            if (focused_session && focused_session != active_session)
                term_activate_session(focused_session);

            /* All GUI keyboard input is routed through the currently focused
               window. Editors and applications never consume the PS/2 queue
               themselves, so switching focus cannot strand input in an app. */
            if (key && focused && focused->key_handler)
                focused->key_handler(focused, key);
            else if (key && focused_session)
                term_handle_session_key(focused_session, key);
            else if (!focused && !wm_has_open_windows()) {
                /* Return to the console only when every window is closed.
                   Minimized windows remain on the taskbar and keep the GUI alive. */
                term_gui_disable();
            }
        } else if (key) {
            term_handle_session_key(active_session, key);
        }

        {
            int start_action = wm_take_start_action();
            if (start_action == 1) term_execute("terminal");
            else if (start_action == 2) file_manager_open();
            else if (start_action == 3) file_manager_open_at("/usr/bin");
            else if (start_action == 4) wm_open_about_window();
        }

        editor_poll();
        file_manager_poll();
        if (!key)
            task_yield();
    }
}

void update_terminal() {
    int key = readKey();

    if (key != 0) {
        term_print_char(key);
    }
}