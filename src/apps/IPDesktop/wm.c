#include "../../include/desktop.h"
#include "../../include/gfx.h"
#include <stdint.h>
#include <string.h>

#define WINDOW_BACKGROUND 0x00101010u
#define WINDOW_TITLEBAR   0x00263A52u
#define WINDOW_TITLEBAR_FOCUSED 0x00345678u
#define WINDOW_BORDER     0x00AAB7C4u
#define WINDOW_TITLE      0x00FFFFFFu
#define WINDOW_CLOSE      0x00C84A4Au
#define WINDOW_MINIMIZE   0x006B7890u
#define WINDOW_MAXIMIZE   0x002D9CDBu
#define DESKTOP_TOP       0x00091425u
#define DESKTOP_BOTTOM    0x001B3156u
#define DESKTOP_ACCENT    0x00234266u
#define TASKBAR_BG        0x000C1524u
#define TASKBAR_BUTTON    0x001A2B42u
#define TASKBAR_ACTIVE    0x00253F5Eu
#define TASKBAR_EDGE      0x003A789Bu
#define START_BG          0x00294B68u
#define START_MENU_BG     0x00152234u
#define WM_TITLEBAR_HEIGHT 22
#define WM_TASKBAR_HEIGHT 34
#define WM_MIN_WIDTH 160
#define WM_MIN_HEIGHT 100
#define WM_SHADOW_EXTENT 4

static Window_t windows[MAX_WINDOWS];
static Window_t *window_order[MAX_WINDOWS];
static int window_count;

static int wm_start_menu_open;
static volatile int wm_pending_start_action;

static int wm_work_bottom(void)
{
    int bottom = (int)gfx_height() - WM_TASKBAR_HEIGHT;
    return bottom < 1 ? 1 : bottom;
}

static uint32_t wm_rgb_lerp(uint32_t a, uint32_t b, uint32_t t, uint32_t max)
{
    uint32_t ar=(a>>16)&255u, ag=(a>>8)&255u, ab=a&255u;
    uint32_t br=(b>>16)&255u, bg=(b>>8)&255u, bb=b&255u;
    uint32_t r=(ar*(max-t)+br*t)/max;
    uint32_t g=(ag*(max-t)+bg*t)/max;
    uint32_t bl=(ab*(max-t)+bb*t)/max;
    return (r<<16)|(g<<8)|bl;
}

static void wm_draw_wallpaper(int x, int y, int width, int height)
{
    int sw=(int)gfx_width(), sh=(int)gfx_height();
    if (sh < 2) sh=2;
    for (int row=y; row<y+height; ++row) {
        uint32_t t=(uint32_t)(row<0?0:row);
        if (t>(uint32_t)(sh-1)) t=(uint32_t)(sh-1);
        gfx_draw_hline(x,row,width,wm_rgb_lerp(DESKTOP_TOP,DESKTOP_BOTTOM,t,(uint32_t)(sh-1)));
    }
    gfx_draw_circle(sw-150,145,118,DESKTOP_ACCENT);
    gfx_draw_circle(sw-150,145,92,DESKTOP_ACCENT);
    gfx_draw_circle(125,sh-120,74,DESKTOP_ACCENT);
}

static int wm_is_taskbar_window(const Window_t *window)
{
    return window && !window->closed && (window->visible || window->minimized);
}

static int wm_taskbar_count(void)
{
    int count=0;
    for (int i=0;i<window_count;++i)
        if (wm_is_taskbar_window(window_order[i])) ++count;
    return count;
}

static int wm_taskbar_button_width(int count)
{
    int sw=(int)gfx_width(), available=sw-168, width;
    if (count<=0) return 120;
    if (available<count*48) return 48;
    width=(available-(count-1)*4)/count;
    if (width>156) width=156;
    if (width<48) width=48;
    return width;
}

static void wm_draw_taskbar(void)
{
    int sw=(int)gfx_width(), sh=(int)gfx_height();
    int y=sh-WM_TASKBAR_HEIGHT, count=wm_taskbar_count();
    int bw=wm_taskbar_button_width(count), slot=0;
    gfx_draw_rect(0,y,sw,WM_TASKBAR_HEIGHT,TASKBAR_BG);
    gfx_draw_hline(0,y,sw,TASKBAR_EDGE);
    gfx_draw_rect(8,y+5,72,24,START_BG);
    gfx_draw_rect_outline(8,y+5,72,24,TASKBAR_EDGE);
    gfx_draw_text(20,y+9,"IPSOS",WINDOW_TITLE);
    for (int i=0;i<window_count;++i) {
        Window_t *window=window_order[i];
        int bx, focused, n=0;
        char label[22];
        if (!wm_is_taskbar_window(window)) continue;
        bx=88+slot*(bw+4);
        ++slot;
        if (bx+bw>sw-68) continue;
        focused=(window==wm_get_focused_window() && window->visible);
        gfx_draw_rect(bx,y+5,bw,24,focused?TASKBAR_ACTIVE:TASKBAR_BUTTON);
        gfx_draw_rect_outline(bx,y+5,bw,24,focused?TASKBAR_EDGE:WINDOW_BORDER);
        if (window->title) {
            while (window->title[n] && n<18 && n<bw/8-2) {
                label[n]=window->title[n];
                ++n;
            }
        }
        if (!n) label[n++]='W';
        label[n]='\0';
        gfx_draw_text(bx+7,y+9,label,WINDOW_TITLE);
    }
    gfx_draw_text(sw-58,y+9,"READY",0x0096B7D7u);
}

static int wm_start_menu_y(void)
{
    return (int)gfx_height()-WM_TASKBAR_HEIGHT-146;
}

static void wm_draw_start_menu(void)
{
    int x=8,y=wm_start_menu_y();
    gfx_draw_rect(x+3,y+3,218,142,0x00060D17u);
    gfx_draw_rect(x,y,218,142,START_MENU_BG);
    gfx_draw_rect(x,y,218,30,START_BG);
    gfx_draw_rect_outline(x,y,218,142,TASKBAR_EDGE);
    gfx_draw_text(x+12,y+9,"IPSOS  |  APPLICATIONS",WINDOW_TITLE);
    gfx_draw_hline(x+8,y+32,202,0x00344B64u);
    gfx_draw_text(x+15,y+43,"Terminal",0x00E4EDF7u);
    gfx_draw_text(x+15,y+69,"File Manager",0x00E4EDF7u);
    gfx_draw_text(x+15,y+95,"Applications  (/usr/bin)",0x00E4EDF7u);
    gfx_draw_text(x+15,y+121,"About IPSOS",0x00E4EDF7u);
}

static void wm_about_render(Window_t *window)
{
    int x,y,w,h;
    if (!window) return;
    x=window->x+1; y=window->y+WM_TITLEBAR_HEIGHT;
    w=window->w-2; h=window->h-WM_TITLEBAR_HEIGHT-1;
    if (w<=0 || h<=0) return;
    gfx_draw_rect(x,y,w,h,0x00131E2Du);
    gfx_draw_text(x+22,y+24,"IPSOS OPERATING SYSTEM",0x007CC7F0u);
    gfx_draw_text(x+22,y+54,"A self-hosted hobby operating system.",WINDOW_TITLE);
    gfx_draw_text(x+22,y+78,"Built, changed and rebuilt inside IPSOS.",0x00B8C6D8u);
    gfx_draw_text(x+22,y+116,"Desktop preview  |  i686  |  FAT32",0x008CA2BCu);
    gfx_draw_text(x+22,y+h-28,"Welcome home.",0x007CC7F0u);
}

static Window_t *wm_about_window;

void wm_open_about_window(void)
{
    if (wm_about_window) {
        if (!wm_about_window->closed) {
            if (wm_about_window->minimized) wm_show(wm_about_window);
            wm_focus(wm_about_window);
            return;
        }
        /* A close click marks the window closed; remove its old WM slot before
           creating another About window, even if the desktop poll has not run. */
        wm_destroy(wm_about_window);
        wm_about_window = 0;
    }
    wm_about_window=wm_create(180,110,430,250,"About IPSOS",1);
    if (wm_about_window) wm_set_renderer(wm_about_window,wm_about_render);
}

static void wm_launch_start_item(int item)
{
    /* The desktop worker only queues the request. The terminal's main loop
       creates the app window, keeping app/session state on one task. */
    wm_pending_start_action = item + 1;
    wm_start_menu_open = 0;
    desktop_invalidate();
}

#define WM_DIRTY_MAX 16u
typedef struct WmDirtyRect { int x, y, width, height; } WmDirtyRect;
static WmDirtyRect wm_dirty_rects[WM_DIRTY_MAX];
static uint32_t wm_dirty_count;
static int wm_dirty_full = 1;

static uint32_t wm_irq_save(void)
{
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void wm_irq_restore(uint32_t flags)
{
    if (flags & 0x200u) __asm__ volatile("sti" : : : "memory");
}

int wm_take_start_action(void)
{
    int action;
    uint32_t flags = wm_irq_save();
    action = wm_pending_start_action;
    wm_pending_start_action = 0;
    wm_irq_restore(flags);
    return action;
}

void wm_invalidate_all(void)
{
    uint32_t flags = wm_irq_save();
    wm_dirty_full = 1;
    wm_dirty_count = 0;
    wm_irq_restore(flags);
}

void wm_invalidate_rect(int x, int y, int width, int height)
{
    int64_t left = x, top = y;
    int64_t right = (int64_t)x + width;
    int64_t bottom = (int64_t)y + height;
    int sw = (int)gfx_width();
    int sh = (int)gfx_height();

    uint32_t flags;
    if (width <= 0 || height <= 0 || sw <= 0 || sh <= 0) return;
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > sw) right = sw;
    if (bottom > sh) bottom = sh;
    if (left >= right || top >= bottom) return;

    flags = wm_irq_save();
    if (wm_dirty_full) { wm_irq_restore(flags); return; }
    for (uint32_t i = 0; i < wm_dirty_count;) {
        WmDirtyRect *r = &wm_dirty_rects[i];
        int64_t rr = (int64_t)r->x + r->width;
        int64_t rb = (int64_t)r->y + r->height;
        if (left <= rr && right >= r->x && top <= rb && bottom >= r->y) {
            if (r->x < left) left = r->x;
            if (r->y < top) top = r->y;
            if (rr > right) right = rr;
            if (rb > bottom) bottom = rb;
            wm_dirty_rects[i] = wm_dirty_rects[--wm_dirty_count];
            i = 0;
        } else ++i;
    }

    if (wm_dirty_count == WM_DIRTY_MAX) {
        wm_dirty_full = 1;
        wm_dirty_count = 0;
        wm_irq_restore(flags);
        return;
    }
    wm_dirty_rects[wm_dirty_count++] = (WmDirtyRect){
        (int)left, (int)top, (int)(right - left), (int)(bottom - top)
    };
    wm_irq_restore(flags);
}

/* Window shadows extend four pixels beyond the window's right/bottom
   edges. Every invalidation of a window's old bounds must include them,
   otherwise stale shadow pixels remain after moving, hiding or destroying it. */
static void wm_invalidate_window_area(int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0) return;
    desktop_invalidate_rect(x, y,
                            width + WM_SHADOW_EXTENT,
                            height + WM_SHADOW_EXTENT);
}

static int wm_rect_intersects(int ax, int ay, int aw, int ah,
                              int bx, int by, int bw, int bh)
{
    return aw > 0 && ah > 0 && bw > 0 && bh > 0 &&
           ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}

static void wm_draw_in_region(Window_t *window, int rx, int ry, int rw, int rh)
{
    int tx1, ty1, tx2, ty2;
    int min_x, max_x, close_x;

    if (!window || !window->visible || window->w <= 0 || window->h <= 0) return;

    gfx_draw_rect(window->x + 4, window->y + 4, window->w, window->h, 0x00040A14u);
    gfx_draw_rect(window->x, window->y, window->w, window->h, WINDOW_BACKGROUND);
    gfx_draw_rect(window->x, window->y, window->w, WM_TITLEBAR_HEIGHT,
                  (window_count > 0 && window_order[window_count - 1] == window)
                      ? WINDOW_TITLEBAR_FOCUSED : WINDOW_TITLEBAR);
    gfx_draw_rect_outline(window->x, window->y, window->w, window->h, WINDOW_BORDER);

    min_x = window->x + window->w - 46;
    max_x = window->x + window->w - 31;
    close_x = window->x + window->w - 16;
    if (window->w >= 62) {
        gfx_draw_rect(min_x, window->y + 5, 10, 10, WINDOW_MINIMIZE);
        gfx_draw_hline(min_x + 2, window->y + 12, 6, WINDOW_TITLE);
        gfx_draw_rect(max_x, window->y + 5, 10, 10, WINDOW_MAXIMIZE);
        gfx_draw_rect_outline(max_x + 2, window->y + 7, 6, 6, WINDOW_TITLE);
        if (window->maximized)
            gfx_draw_hline(max_x + 3, window->y + 9, 4, WINDOW_TITLE);
        gfx_draw_rect(close_x, window->y + 5, 10, 10, WINDOW_CLOSE);
        gfx_draw_line(close_x + 2, window->y + 7, close_x + 7, window->y + 12, WINDOW_TITLE);
        gfx_draw_line(close_x + 7, window->y + 7, close_x + 2, window->y + 12, WINDOW_TITLE);
    }

    if (window->title && window->w > 56) {
        tx1 = window->x + 6;
        ty1 = window->y + 1;
        tx2 = window->x + window->w - (window->w >= 62 ? 50 : 8);
        ty2 = window->y + WM_TITLEBAR_HEIGHT - 1;
        if (tx1 < rx) tx1 = rx;
        if (ty1 < ry) ty1 = ry;
        if (tx2 > rx + rw) tx2 = rx + rw;
        if (ty2 > ry + rh) ty2 = ry + rh;
        if (tx1 < tx2 && ty1 < ty2) {
            gfx_set_clip(tx1, ty1, tx2 - tx1, ty2 - ty1);
            gfx_draw_text(window->x + 8, window->y + 3, window->title, WINDOW_TITLE);
            gfx_set_clip(rx, ry, rw, rh);
        }
    }

    if (!window->maximized && window->w >= WM_MIN_WIDTH && window->h >= WM_MIN_HEIGHT) {
        int gx = window->x + window->w - 13;
        int gy = window->y + window->h - 13;
        gfx_draw_line(gx + 5, gy + 11, gx + 11, gy + 5, 0x007B8A9Du);
        gfx_draw_line(gx + 8, gy + 11, gx + 11, gy + 8, 0x007B8A9Du);
    }
}

static void wm_paint_region(int x, int y, int width, int height)
{
    gfx_set_clip(x, y, width, height);
    wm_draw_wallpaper(x, y, width, height);

    for (int i = 0; i < window_count; ++i) {
        Window_t *window = window_order[i];
        int client_x, client_y, client_w, client_h;
        int cx1, cy1, cx2, cy2;

        if (!window || !window->visible ||
            !wm_rect_intersects(x, y, width, height,
                                window->x, window->y,
                                window->w + WM_SHADOW_EXTENT,
                                window->h + WM_SHADOW_EXTENT))
            continue;

        wm_draw_in_region(window, x, y, width, height);
        if (!window->render_content) continue;

        client_x = window->x + 1;
        client_y = window->y + WM_TITLEBAR_HEIGHT;
        client_w = window->w - 2;
        client_h = window->h - WM_TITLEBAR_HEIGHT - 1;
        cx1 = client_x > x ? client_x : x;
        cy1 = client_y > y ? client_y : y;
        cx2 = client_x + client_w < x + width ? client_x + client_w : x + width;
        cy2 = client_y + client_h < y + height ? client_y + client_h : y + height;
        if (cx1 < cx2 && cy1 < cy2) {
            gfx_set_clip(cx1, cy1, cx2 - cx1, cy2 - cy1);
            window->render_content(window);
            gfx_set_clip(x, y, width, height);
        }
    }
    wm_draw_taskbar();
    if (wm_start_menu_open)
        wm_draw_start_menu();
    gfx_reset_clip();
}

/* GPU-backed window callbacks run only after the software framebuffer has
   been uploaded. They render into the shared VirGL display resource, so they
   must not be called from wm_paint_region before gfx_present(). */
void wm_render_gl_windows(void)
{
    for (int i = 0; i < window_count; ++i) {
        Window_t *window = window_order[i];
        if (window && window->visible && !window->closed && window->render_gl_content)
            window->render_gl_content(window);
    }
}

void wm_poll(void)
{
    if (wm_about_window && wm_about_window->closed) {
        wm_destroy(wm_about_window);
        wm_about_window = 0;
    }
}

void wm_draw_all(void)
{
    WmDirtyRect snapshot[WM_DIRTY_MAX];
    uint32_t flags = wm_irq_save();
    uint32_t count = wm_dirty_count;
    int full = wm_dirty_full;

    if (count > WM_DIRTY_MAX) count = WM_DIRTY_MAX;
    for (uint32_t i = 0; i < count; ++i) snapshot[i] = wm_dirty_rects[i];
    wm_dirty_count = 0;
    wm_dirty_full = 0;
    wm_irq_restore(flags);

    if (full) {
        wm_paint_region(0, 0, (int)gfx_width(), (int)gfx_height());
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        WmDirtyRect r = snapshot[i];
        wm_paint_region(r.x, r.y, r.width, r.height);
    }
}

void wm_draw(Window_t *window)
{
    gfx_set_clip(0, 0, (int)gfx_width(), (int)gfx_height());
    wm_draw_in_region(window, 0, 0, (int)gfx_width(), (int)gfx_height());
    gfx_reset_clip();
}

void wm_focus(Window_t *window)
{
    int index = -1;

    if (!window)
        return;

    for (int i = 0; i < window_count; ++i) {
        if (window_order[i] == window) {
            index = i;
            break;
        }
    }

    if (index < 0 || index == window_count - 1)
        return;

    for (int i = index; i < window_count - 1; ++i)
        window_order[i] = window_order[i + 1];

    window_order[window_count - 1] = window;
    for (int i = 0; i < window_count; ++i)
        window_order[i]->z = i;

    desktop_invalidate();
}


Window_t *wm_get_focused_window(void)
{
    Window_t *focused = 0;
    uint32_t flags = wm_irq_save();
    for (int i = window_count - 1; i >= 0; --i) {
        Window_t *window = window_order[i];
        if (window && window->visible && !window->closed) {
            focused = window;
            break;
        }
    }
    wm_irq_restore(flags);
    return focused;
}

int wm_has_open_windows(void)
{
    int found = 0;
    uint32_t flags = wm_irq_save();
    for (int i = 0; i < window_count; ++i) {
        Window_t *window = window_order[i];
        if (window && !window->closed && (window->visible || window->minimized)) {
            found = 1;
            break;
        }
    }
    wm_irq_restore(flags);
    return found;
}

static void wm_focus_top_visible(void)
{
    for (int i = window_count - 1; i >= 0; --i) {
        Window_t *candidate = window_order[i];
        if (candidate && candidate->visible && !candidate->closed) {
            wm_focus(candidate);
            return;
        }
    }
    desktop_invalidate();
}

void wm_close(Window_t *window)
{
    if (!window) return;
    window->visible = 0;
    window->closed = 1;
    window->minimized = 0;
    window->maximized = 0;
    desktop_invalidate();
    wm_focus_top_visible();
}

void wm_hide(Window_t *window)
{
    if (!window) return;
    window->visible = 0;
    window->minimized = 0;
    wm_invalidate_window_area(window->x, window->y, window->w, window->h);
}

void wm_minimize(Window_t *window)
{
    if (!window || window->closed) return;
    window->visible = 0;
    window->minimized = 1;
    desktop_invalidate();
    wm_focus_top_visible();
}

void wm_toggle_maximize(Window_t *window)
{
    int work_bottom = wm_work_bottom();
    int sw = (int)gfx_width();
    if (!window || window->closed) return;

    if (window->maximized) {
        window->x = window->restore_x;
        window->y = window->restore_y;
        window->w = window->restore_w;
        window->h = window->restore_h;
        window->maximized = 0;
    } else {
        window->restore_x = window->x;
        window->restore_y = window->y;
        window->restore_w = window->w;
        window->restore_h = window->h;
        window->x = 0;
        window->y = 0;
        window->w = sw;
        window->h = work_bottom;
        window->maximized = 1;
    }
    desktop_invalidate();
}

void wm_show(Window_t *window)
{
    if (!window || window->closed) return;
    window->visible = 1;
    window->minimized = 0;
    wm_focus(window);
    desktop_invalidate();
}

void wm_set_title(Window_t *window, const char *title)
{
    if (!window) return;
    window->title = title;
    desktop_invalidate_rect(window->x, window->y, window->w, WM_TITLEBAR_HEIGHT);
}

void wm_destroy(Window_t *window)
{
    int index = -1;
    int old_x, old_y, old_w, old_h;
    uint32_t flags;
    if (!window) return;

    flags = wm_irq_save();
    for (int i = 0; i < window_count; ++i) {
        if (window_order[i] == window) { index = i; break; }
    }
    if (index < 0) { wm_irq_restore(flags); return; }

    old_x = window->x; old_y = window->y;
    old_w = window->w; old_h = window->h;
    for (int i = index; i < window_count - 1; ++i)
        window_order[i] = window_order[i + 1];
    --window_count;
    window_order[window_count] = 0;
    window->visible = 0;
    window->closed = 1;
    window->minimized = 0;
    window->maximized = 0;
    window->render_content = 0;
    window->render_gl_content = 0;
    window->key_handler = 0;
    window->mouse_handler = 0;
    window->title = 0;
    for (int i = 0; i < window_count; ++i)
        window_order[i]->z = i;
    wm_irq_restore(flags);
    wm_invalidate_window_area(old_x, old_y, old_w, old_h);
}

Window_t *wm_create(int x, int y, int w, int h, const char *title, int visible)
{
    Window_t *window;
    int slot = -1;
    int screen_w = (int)gfx_width();
    int screen_h = (int)gfx_height();

    if (window_count >= MAX_WINDOWS || w < 40 || h < WM_TITLEBAR_HEIGHT + 8 ||
        screen_w == 0 || screen_h == 0)
        return 0;

    {
        int work_h = wm_work_bottom();
        if (w > screen_w) w = screen_w;
        if (h > work_h) h = work_h;
        if (w < 40 || h < WM_TITLEBAR_HEIGHT + 8) return 0;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x > screen_w - w) x = screen_w - w;
        if (y > work_h - h) y = work_h - h;
    }

    for (int candidate = 0; candidate < MAX_WINDOWS; ++candidate) {
        int used = 0;
        for (int i = 0; i < window_count; ++i) {
            if (window_order[i] == &windows[candidate]) {
                used = 1;
                break;
            }
        }
        if (!used) { slot = candidate; break; }
    }
    if (slot < 0)
        return 0;

    window = &windows[slot];
    window->x = x;
    window->y = y;
    window->w = w;
    window->h = h;
    window->title = title;
    window->z = window_count;
    window->visible = visible ? 1 : 0;
    window->closed = 0;
    window->minimized = 0;
    window->maximized = 0;
    window->restore_x = x;
    window->restore_y = y;
    window->restore_w = w;
    window->restore_h = h;
    window->render_content = 0;
    window->render_gl_content = 0;
    window->key_handler = 0;
    window->mouse_handler = 0;

    window_order[window_count] = window;
    ++window_count;

    if (window->visible)
        wm_focus(window);

    wm_invalidate_window_area(window->x, window->y, window->w, window->h);
    return window;
}


void wm_set_renderer(Window_t *window, WindowRenderFn renderer)
{
    if (!window)
        return;

    window->render_content = renderer;
    desktop_invalidate_rect(window->x + 1, window->y + WM_TITLEBAR_HEIGHT,
                            window->w - 2, window->h - WM_TITLEBAR_HEIGHT - 1);
}


void wm_set_input_handlers(Window_t *window, WindowKeyFn key_handler, WindowMouseFn mouse_handler)
{
    if (!window) return;
    window->key_handler = key_handler;
    window->mouse_handler = mouse_handler;
}

void wm_resize(Window_t *window, int w, int h)
{
    int max_w = (int)gfx_width();
    int max_h = wm_work_bottom();
    if (!window || window->closed || window->maximized ||
        w < WM_MIN_WIDTH || h < WM_MIN_HEIGHT)
        return;

    if (w > max_w) w = max_w;
    if (h > max_h) h = max_h;
    if (window->x + w > max_w) window->x = max_w - w;
    if (window->y + h > max_h) window->y = max_h - h;
    window->w = w;
    window->h = h;
    window->restore_x = window->x;
    window->restore_y = window->y;
    window->restore_w = w;
    window->restore_h = h;
    desktop_invalidate();
}

void wm_set_pos(Window_t *window, int x, int y)
{
    int sw = (int)gfx_width();
    int work_bottom = wm_work_bottom();
    if (!window || window->maximized) return;

    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > sw - window->w) x = sw - window->w;
    if (y > work_bottom - window->h) y = work_bottom - window->h;

    if (window->x == x && window->y == y) return;

    {
        int old_x = window->x;
        int old_y = window->y;
        window->x = x;
        window->y = y;
        window->restore_x = x;
        window->restore_y = y;
        wm_invalidate_window_area(old_x, old_y, window->w, window->h);
        wm_invalidate_window_area(window->x, window->y, window->w, window->h);
    }
}

void wm_unvisible(Window_t *window)
{
    if (window)
        wm_close(window);
}


void wm_handle_mouse(int x, int y, int buttons)
{
    enum { WM_DRAG_NONE, WM_DRAG_MOVE, WM_DRAG_RESIZE };
    static int previous_left;
    static Window_t *drag_window;
    static int drag_kind;
    static int drag_offset_x;
    static int drag_offset_y;
    int left = (buttons & 1) != 0;
    int sw = (int)gfx_width();
    int sh = (int)gfx_height();
    int taskbar_y = sh - WM_TASKBAR_HEIGHT;

    if (left && !previous_left) {
        drag_window = 0;
        drag_kind = WM_DRAG_NONE;

        if (wm_start_menu_open) {
            int mx = 8, my = wm_start_menu_y();
            if (x >= mx && x < mx + 218 && y >= my && y < my + 142) {
                int row = (y - my - 34) / 26;
                if (row >= 0 && row < 4)
                    wm_launch_start_item(row);
                else {
                    wm_start_menu_open = 0;
                    desktop_invalidate();
                }
                previous_left = left;
                return;
            }
            wm_start_menu_open = 0;
            desktop_invalidate();
        }

        if (y >= taskbar_y) {
            if (x >= 8 && x < 80) {
                wm_start_menu_open = !wm_start_menu_open;
                desktop_invalidate();
                previous_left = left;
                return;
            }

            {
                int count = wm_taskbar_count();
                int bw = wm_taskbar_button_width(count);
                int slot = 0;
                for (int i = 0; i < window_count; ++i) {
                    Window_t *window = window_order[i];
                    int bx;
                    if (!wm_is_taskbar_window(window)) continue;
                    bx = 88 + slot * (bw + 4);
                    ++slot;
                    if (bx + bw > sw - 68) continue;
                    if (x >= bx && x < bx + bw) {
                        if (window->visible && wm_get_focused_window() == window)
                            wm_minimize(window);
                        else
                            wm_show(window);
                        previous_left = left;
                        return;
                    }
                }
            }
            previous_left = left;
            return;
        }

        for (int i = window_count - 1; i >= 0; --i) {
            Window_t *window = window_order[i];
            if (!window || !window->visible || window->closed)
                continue;
            if (x < window->x || y < window->y ||
                x >= window->x + window->w || y >= window->y + window->h)
                continue;

            wm_focus(window);

            if (!window->maximized &&
                x >= window->x + window->w - 16 &&
                y >= window->y + window->h - 16) {
                drag_window = window;
                drag_kind = WM_DRAG_RESIZE;
                drag_offset_x = window->w - (x - window->x);
                drag_offset_y = window->h - (y - window->y);
            } else if (y < window->y + WM_TITLEBAR_HEIGHT) {
                int local_x = x - window->x;
                if (window->w >= 62 && y >= window->y + 3 && y < window->y + 18) {
                    if (local_x >= window->w - 20) {
                        wm_close(window);
                    } else if (local_x >= window->w - 35) {
                        wm_toggle_maximize(window);
                    } else if (local_x >= window->w - 50) {
                        wm_minimize(window);
                    } else {
                        if (window->maximized) {
                            int restore_w = window->restore_w;
                            wm_toggle_maximize(window);
                            wm_set_pos(window, x - restore_w / 2, y - 10);
                        }
                        drag_window = window;
                        drag_kind = WM_DRAG_MOVE;
                        drag_offset_x = x - window->x;
                        drag_offset_y = y - window->y;
                    }
                } else {
                    drag_window = window;
                    drag_kind = WM_DRAG_MOVE;
                    drag_offset_x = x - window->x;
                    drag_offset_y = y - window->y;
                }
            } else if (window->mouse_handler) {
                window->mouse_handler(window,
                                      x - window->x - 1,
                                      y - window->y - WM_TITLEBAR_HEIGHT,
                                      buttons);
            }
            break;
        }
    }

    if (left && drag_window) {
        if (drag_kind == WM_DRAG_MOVE)
            wm_set_pos(drag_window, x - drag_offset_x, y - drag_offset_y);
        else if (drag_kind == WM_DRAG_RESIZE)
            wm_resize(drag_window,
                      x - drag_window->x + drag_offset_x,
                      y - drag_window->y + drag_offset_y);
    }

    if (!left) {
        drag_window = 0;
        drag_kind = WM_DRAG_NONE;
    }
    previous_left = left;
}
