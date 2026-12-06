/**
 * @file ui_gesture.c
 * @brief 统一触摸手势仲裁器实现
 *
 * 事件流：PRESSED 只记录原点；第一次 PRESSING 才决定模式（横向翻页 /
 * 纵向抽屉 / 左边缘返回）。决定之前不占用任何全局状态，因此不会再出现
 * “page_drag 的 pending 把 page_swipe 堵死”的问题。
 */
#include "core/ui/ui_gesture.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "ui_gesture";

#define G_DEAD_ZONE_PX   12
#define G_FLICK_PX       40
#define G_VEL_THRESH     400    /* px/s */
#define G_EDGE_PX        32     /* 左边缘热区 */
#define G_EDGE_FLICK_PX  64
#define G_EDGE_VEL       300    /* px/s */
#define G_ANIM_MS        200
#define G_NAV_ANIM_MS    120
#define G_VEL_SAMPLES    6
#define G_WATCHDOG_MS    100
#define G_CLICK_DEAD_ZONE_PX 10
#define G_CLICK_SUPPRESS_MS  400
#define G_DRAWER_MAX     2
#define G_EDGE_MAX       12
#define G_OPEN_TRIGGERS  12

typedef enum {
    PH_IDLE = 0,
    PH_PENDING,
    PH_H,
    PH_V,
    PH_EDGE,
    PH_ANIM,
} phase_t;

typedef enum {
    ROLE_NONE = 0,
    ROLE_PAGER,
    ROLE_DRAWER_OPEN,
    ROLE_DRAWER_CLOSE,
    ROLE_EDGE,
} role_t;

struct ui_drawer {
    bool valid;
    lv_obj_t *screen;
    lv_obj_t *panel;
    lv_obj_t *host_screen;
    lv_obj_t *open_obj[G_OPEN_TRIGGERS];
    uint8_t open_obj_count;
    int32_t closed_y;
    void (*ensure)(void *ctx);
    void *ensure_ctx;
};

typedef struct {
    bool valid;
    lv_obj_t *screen;
    bool (*cb)(void *ctx);
    void *ctx;
} edge_reg_t;

static lv_obj_t *s_root;
static lv_obj_t *s_main_screen;

static ui_drawer_t s_drawers[G_DRAWER_MAX];
static edge_reg_t s_edges[G_EDGE_MAX];

static phase_t s_phase = PH_IDLE;
static role_t s_role = ROLE_NONE;
static lv_obj_t *s_src_obj;
static ui_drawer_t *s_drawer;
static bool s_drawer_opening;
static bool s_did_drag;
static uint32_t s_drag_end_tick;
static struct {
    int32_t x0;
    int32_t y0;
    bool pressed;
    bool moved;
    bool vertical;
    uint32_t end_tick;
} s_click_guard;
static bool s_anim_is_pager;
static ui_drawer_t *s_anim_drawer;
static bool s_anim_drawer_open;
static ui_drawer_t *s_edge_drawer;

/* 横向 pager */
static lv_obj_t *s_pager;
static int32_t s_page_w = 1;
static uint32_t s_page_count = 1;
static bool s_pager_instant = false;
static int32_t s_pager_drawer_page = -1;
static void (*s_pager_page_cb)(uint32_t page, void *ctx) = NULL;
static void *s_pager_page_ctx = NULL;

static void pager_page_changed(void);
static int32_t s_start_scroll;
static int32_t s_start_page;

/* 按压原点 / 重锚点 */
static int32_t s_x0, s_y0;
static int32_t s_press_x, s_press_y;
static int64_t s_t0;
static int32_t s_start_y;

/* 速度采样环 */
static uint32_t s_vt[G_VEL_SAMPLES];
static int32_t s_vs[G_VEL_SAMPLES];
static uint8_t s_vi, s_vn;

static lv_timer_t *s_watchdog;

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void vel_reset(void)
{
    s_vi = 0;
    s_vn = 0;
}

static void vel_push(int32_t pos)
{
    s_vt[s_vi] = lv_tick_get();
    s_vs[s_vi] = pos;
    s_vi = (uint8_t)((s_vi + 1) % G_VEL_SAMPLES);
    if (s_vn < G_VEL_SAMPLES) {
        s_vn++;
    }
}

static int32_t vel_get(void)
{
    if (s_vn < 2) {
        return 0;
    }
    const uint8_t last = (uint8_t)((s_vi + G_VEL_SAMPLES - 1) % G_VEL_SAMPLES);
    const uint8_t first = (uint8_t)((s_vi + G_VEL_SAMPLES - s_vn) % G_VEL_SAMPLES);
    const int32_t dt = (int32_t)(s_vt[last] - s_vt[first]);
    if (dt <= 0) {
        return 0;
    }
    return (s_vs[last] - s_vs[first]) * 1000 / dt;
}

static int32_t page_at(int32_t scroll)
{
    int32_t page = (scroll + s_page_w / 2) / s_page_w;
    if (page < 0) page = 0;
    if (page >= (int32_t)s_page_count) page = (int32_t)s_page_count - 1;
    return page;
}

static bool scroll_obj_h(lv_obj_t *so)
{
    if (so == NULL) return false;
    const lv_dir_t dir = lv_obj_get_scroll_dir(so);
    return (dir & (LV_DIR_LEFT | LV_DIR_RIGHT)) != 0;
}

/* 列表还能朝拖动方向继续滚时，让给列表 */
static bool scroll_obj_can_v(lv_obj_t *so, int32_t dy)
{
    if (so == NULL) return false;
    const lv_dir_t dir = lv_obj_get_scroll_dir(so);
    if ((dir & (LV_DIR_TOP | LV_DIR_BOTTOM)) == 0) {
        return false;
    }
    if (dy > 0) {
        return lv_obj_get_scroll_top(so) > 0;
    }
    if (dy < 0) {
        return lv_obj_get_scroll_bottom(so) > 0;
    }
    return false;
}

static ui_drawer_t *drawer_by_panel(lv_obj_t *obj)
{
    for (uint8_t i = 0; i < G_DRAWER_MAX; i++) {
        if (s_drawers[i].valid && s_drawers[i].panel == obj) {
            return &s_drawers[i];
        }
    }
    return NULL;
}

static ui_drawer_t *drawer_by_open_obj(lv_obj_t *obj)
{
    for (uint8_t i = 0; i < G_DRAWER_MAX; i++) {
        ui_drawer_t *d = &s_drawers[i];
        if (!d->valid) continue;
        for (uint8_t k = 0; k < d->open_obj_count; k++) {
            if (d->open_obj[k] == obj) {
                return d;
            }
        }
    }
    return NULL;
}

static ui_drawer_t *drawer_by_direction(int32_t dy)
{
    /* 向下拖 → 顶部抽屉；向上拖 → 底部抽屉 */
    for (uint8_t i = 0; i < G_DRAWER_MAX; i++) {
        ui_drawer_t *d = &s_drawers[i];
        if (!d->valid) continue;
        if (dy > 0 && d->closed_y < 0) return d;
        if (dy < 0 && d->closed_y > 0) return d;
    }
    return NULL;
}

static edge_reg_t *edge_by_screen(lv_obj_t *screen)
{
    for (uint8_t i = 0; i < G_EDGE_MAX; i++) {
        if (s_edges[i].valid && s_edges[i].screen == screen) {
            return &s_edges[i];
        }
    }
    return NULL;
}

static role_t role_of(lv_obj_t *obj)
{
    if (s_pager != NULL && obj == s_pager) {
        return ROLE_PAGER;
    }
    if (drawer_by_panel(obj) != NULL) {
        return ROLE_DRAWER_CLOSE;
    }
    if (drawer_by_open_obj(obj) != NULL) {
        return ROLE_DRAWER_OPEN;
    }
    if (edge_by_screen(obj) != NULL) {
        return ROLE_EDGE;
    }
    return ROLE_NONE;
}

static int32_t drawer_open_vel(const ui_drawer_t *d, int32_t vel)
{
    return (d->closed_y < 0) ? vel : -vel;
}

static int32_t drawer_progress_pct(const ui_drawer_t *d, int32_t y)
{
    return ((y - d->closed_y) * 100) / (0 - d->closed_y);
}

/* ------------------------------------------------------------------ */
/* 动画                                                                */
/* ------------------------------------------------------------------ */

static void pager_anim_exec(void *var, int32_t value)
{
    lv_obj_scroll_to_x((lv_obj_t *)var, value, LV_ANIM_OFF);
}

static void pager_anim_done(lv_anim_t *a)
{
    (void)a;
    if (s_phase == PH_ANIM && s_anim_is_pager) {
        s_phase = PH_IDLE;
    }
    s_anim_is_pager = false;
    pager_page_changed();
}

static void drawer_anim_exec(void *var, int32_t value)
{
    lv_obj_set_y((lv_obj_t *)var, value);
}

static void host_screen_delete_cb(lv_event_t *e)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    for (uint8_t i = 0; i < G_DRAWER_MAX; i++) {
        ui_drawer_t *d = &s_drawers[i];
        if (!d->valid) continue;
        if (d->host_screen == obj) {
            d->host_screen = s_main_screen;
        }
        if (d->panel != NULL && lv_obj_get_parent(d->panel) == obj) {
            lv_anim_del(d->panel, drawer_anim_exec);
            lv_obj_set_parent(d->panel, d->screen);
            if (s_anim_drawer == d) {
                s_anim_drawer = NULL;
                if (s_phase == PH_ANIM) s_phase = PH_IDLE;
            }
            if (s_drawer == d) {
                s_drawer = NULL;
                if (s_phase == PH_V) s_phase = PH_IDLE;
            }
        }
    }
}

static void drawer_set_host(ui_drawer_t *d, lv_obj_t *host)
{
    if (d == NULL) return;
    if (host == NULL || !lv_obj_is_valid(host)) {
        host = s_main_screen;
    }
    if (host != NULL && host != s_main_screen) {
        lv_obj_remove_event_cb(host, host_screen_delete_cb);
        lv_obj_add_event_cb(host, host_screen_delete_cb, LV_EVENT_DELETE, NULL);
    }
    d->host_screen = host;
}

static lv_obj_t *drawer_ret_screen(const ui_drawer_t *d)
{
    if (d != NULL && d->host_screen != NULL && lv_obj_is_valid(d->host_screen)) {
        return d->host_screen;
    }
    return s_main_screen;
}

static void drawer_finalize(ui_drawer_t *d, bool open)
{
    if (d == NULL) {
        return;
    }
    lv_obj_set_parent(d->panel, d->screen);
    lv_obj_set_pos(d->panel, 0, 0);
    if (open) {
        lv_screen_load(d->screen);
    } else {
        d->host_screen = NULL;
    }
    s_phase = PH_IDLE;
    s_anim_drawer = NULL;
}

static void drawer_anim_done(lv_anim_t *a)
{
    (void)a;
    ui_drawer_t *d = s_anim_drawer;
    const bool open = s_anim_drawer_open;
    s_anim_drawer = NULL;
    drawer_finalize(d, open);
}

static void pager_anim_start(int32_t target)
{
    if (s_pager == NULL) {
        return;
    }
    lv_anim_del(s_pager, pager_anim_exec);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_pager);
    lv_anim_set_exec_cb(&a, pager_anim_exec);
    lv_anim_set_values(&a, lv_obj_get_scroll_x(s_pager), target);
    lv_anim_set_time(&a, G_ANIM_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, pager_anim_done);
    s_phase = PH_ANIM;
    s_anim_is_pager = true;
    lv_anim_start(&a);
}

static void drawer_anim_start(ui_drawer_t *d, bool open)
{
    if (d == NULL) {
        return;
    }
    lv_anim_del(d->panel, drawer_anim_exec);
    s_anim_drawer = d;
    s_anim_drawer_open = open;
    s_phase = PH_ANIM;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, d->panel);
    lv_anim_set_exec_cb(&a, drawer_anim_exec);
    lv_anim_set_values(&a, lv_obj_get_y(d->panel), open ? 0 : d->closed_y);
    lv_anim_set_time(&a, G_ANIM_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, drawer_anim_done);
    lv_anim_start(&a);
}

/* ------------------------------------------------------------------ */
/* 建立拖拽                                                            */
/* ------------------------------------------------------------------ */

static bool establish_h(void)
{
    if (s_pager == NULL) {
        return false;
    }
    s_phase = PH_H;
    s_did_drag = true;
    vel_reset();
    ESP_LOGI(TAG, "H swipe start (page %d)", (int)s_start_page);
    return true;
}

static bool establish_v(ui_drawer_t *d, bool opening, const lv_point_t *p)
{
    if (d == NULL) {
        return false;
    }
    if (d->ensure != NULL) {
        d->ensure(d->ensure_ctx);
        d->ensure = NULL;
    }
    s_phase = PH_V;
    s_did_drag = true;
    s_drawer = d;
    s_drawer_opening = opening;
    s_press_x = p->x;
    s_press_y = p->y;
    vel_reset();

    lv_obj_t *host = lv_screen_active();
    if (host == NULL) host = s_main_screen;
    lv_anim_del(d->panel, drawer_anim_exec);
    if (opening) {
        drawer_set_host(d, host);
        lv_obj_set_parent(d->panel, host);
        lv_obj_set_pos(d->panel, 0, d->closed_y);
        s_start_y = d->closed_y;
    } else {
        lv_obj_t *ret = drawer_ret_screen(d);
        lv_screen_load(ret);
        lv_obj_set_parent(d->panel, ret);
        lv_obj_set_pos(d->panel, 0, 0);
        s_start_y = 0;
    }
    lv_obj_move_foreground(d->panel);
    ESP_LOGI(TAG, "V drawer start (%s)", opening ? "open" : "close");
    return true;
}

/* ------------------------------------------------------------------ */
/* 松手吸附                                                            */
/* ------------------------------------------------------------------ */

static void pager_page_changed(void)
{
    if (s_pager_page_cb != NULL && s_pager != NULL) {
        s_pager_page_cb((uint32_t)page_at(lv_obj_get_scroll_x(s_pager)),
                        s_pager_page_ctx);
    }
}

static void snap_h(int32_t dx, int32_t vx)
{
    const int32_t ring = vel_get();
    int32_t target = s_start_page;

    if (-dx > G_FLICK_PX || -vx > G_VEL_THRESH || -ring > G_VEL_THRESH) {
        target = s_start_page + 1;
    } else if (dx > G_FLICK_PX || vx > G_VEL_THRESH || ring > G_VEL_THRESH) {
        target = s_start_page - 1;
    } else {
        /* 只允许落到相邻页：慢拖超过半页也最多走一页 */
        const int32_t cur = page_at(lv_obj_get_scroll_x(s_pager));
        if (cur > s_start_page) {
            target = s_start_page + 1;
        } else if (cur < s_start_page) {
            target = s_start_page - 1;
        }
    }
    target = clamp_i32(target, 0, (int32_t)s_page_count - 1);
    ESP_LOGI(TAG, "H swipe end: page %d -> %d (dx=%d vx=%d ring=%d)",
             (int)s_start_page, (int)target, (int)dx, (int)vx, (int)ring);
    if (s_pager_instant) {
        s_phase = PH_IDLE;
        lv_anim_del(s_pager, pager_anim_exec);
        lv_obj_scroll_to_x(s_pager, target * s_page_w, LV_ANIM_OFF);
        pager_page_changed();
    } else {
        pager_anim_start(target * s_page_w);
    }
}

static void snap_v(int32_t dx, int32_t dy, int32_t vx, int32_t vy)
{
    ui_drawer_t *d = s_drawer;
    if (d == NULL) {
        s_phase = PH_IDLE;
        return;
    }
    const int32_t ring = drawer_open_vel(d, vel_get());
    const int32_t open_dy = (d->closed_y < 0) ? dy : -dy;
    const int32_t open_vy = (d->closed_y < 0) ? vy : -vy;
    const bool vert = abs(dy) > abs(dx);
    const bool toward_open = (open_dy > G_FLICK_PX && vert) ||
                             open_vy > G_VEL_THRESH || ring > G_VEL_THRESH;
    const bool toward_closed = (-open_dy > G_FLICK_PX && vert) ||
                               -open_vy > G_VEL_THRESH || -ring > G_VEL_THRESH;

    bool open;
    if (toward_open) {
        open = true;
    } else if (toward_closed) {
        open = false;
    } else {
        open = drawer_progress_pct(d, lv_obj_get_y(d->panel)) > 50;
    }
    ESP_LOGI(TAG, "V drawer end: %s (dy=%d vy=%d ring=%d)",
             open ? "open" : "closed", (int)dy, (int)vy, (int)ring);
    drawer_anim_start(d, open);
}

static void do_edge_back(int32_t dx, int32_t vx)
{
    s_phase = PH_IDLE;
    if (dx <= 0) {
        s_edge_drawer = NULL;
        return;
    }
    if (dx <= G_EDGE_FLICK_PX && vx <= G_EDGE_VEL) {
        s_edge_drawer = NULL;
        return;
    }
    if (s_edge_drawer != NULL) {
        ESP_LOGI(TAG, "edge close drawer (dx=%d vx=%d)", (int)dx, (int)vx);
        ui_gesture_drawer_hide(s_edge_drawer);
        s_edge_drawer = NULL;
        return;
    }
    edge_reg_t *e = edge_by_screen(s_src_obj);
    if (e != NULL && e->valid && e->cb != NULL) {
        ESP_LOGI(TAG, "edge back (dx=%d vx=%d)", (int)dx, (int)vx);
        e->cb(e->ctx);
    }
}

/* ------------------------------------------------------------------ */
/* 方向仲裁                                                            */
/* ------------------------------------------------------------------ */

/**
 * 决定本次触摸属于哪个模式。
 * @param quick true = 松手时才裁决（允许单采样快甩）
 */
static bool adjudicate(bool quick, lv_indev_t *indev, const lv_point_t *p)
{
    const int32_t dx = p->x - s_x0;
    const int32_t dy = p->y - s_y0;
    const int32_t adx = abs(dx);
    const int32_t ady = abs(dy);

    if (quick) {
        if (adx < G_FLICK_PX && ady < G_FLICK_PX) {
            return false;
        }
    } else if (adx <= G_DEAD_ZONE_PX && ady <= G_DEAD_ZONE_PX) {
        return false;
    }

    lv_obj_t *so = (indev != NULL) ? lv_indev_get_scroll_obj(indev) : NULL;

    if (adx >= ady) {
        if (s_role == ROLE_EDGE) {
            if (s_x0 <= G_EDGE_PX && dx > 0) {
                s_phase = PH_EDGE;
                s_did_drag = true;
                s_edge_drawer = NULL;
                return true;
            }
            return false;
        }
        if (s_role == ROLE_DRAWER_CLOSE) {
            /* 抽屉内也可以从屏幕左边缘右滑关闭（避开滑杆等横向控件） */
            if (s_x0 <= G_EDGE_PX && dx > 0) {
                s_phase = PH_EDGE;
                s_did_drag = true;
                s_edge_drawer = drawer_by_panel(s_src_obj);
                return true;
            }
            return false;
        }
        if (s_role == ROLE_PAGER) {
            /* 音乐页容器的左边缘右滑 = 返回，不走翻页（但音乐首页留给左滑进歌曲页） */
            const bool on_home = (s_pager_drawer_page >= 0 &&
                                  page_at(lv_obj_get_scroll_x(s_pager)) == s_pager_drawer_page);
            if (!on_home && s_x0 <= G_EDGE_PX && dx > 0 &&
                edge_by_screen(s_src_obj) != NULL) {
                s_phase = PH_EDGE;
                s_did_drag = true;
                s_edge_drawer = NULL;
                return true;
            }
            if (!scroll_obj_h(so)) {
                return establish_h();
            }
        }
        return false;
    }

    if (s_role == ROLE_DRAWER_CLOSE) {
        ui_drawer_t *d = drawer_by_panel(s_src_obj);
        if (d == NULL) return false;
        if (scroll_obj_can_v(so, dy)) return false;
        return establish_v(d, false, p);
    }
    if (s_role == ROLE_PAGER || s_role == ROLE_DRAWER_OPEN) {
        /* 只允许在指定页（音乐首页）上下拉抽屉 */
        if (s_role == ROLE_PAGER && s_pager_drawer_page >= 0 &&
            page_at(lv_obj_get_scroll_x(s_pager)) != s_pager_drawer_page) {
            return false;
        }
        ui_drawer_t *d = drawer_by_direction(dy);
        if (d == NULL) return false;
        if (scroll_obj_can_v(so, dy)) return false;
        return establish_v(d, true, p);
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* 事件处理                                                            */
/* ------------------------------------------------------------------ */

static void consume_h(lv_indev_t *indev, const lv_point_t *p)
{
    (void)indev;
    /* 音乐首页模式：拖动期间画面完全不动，松手才直接切到相邻页 */
    if (s_pager_instant) return;
    const int32_t dx = p->x - s_x0;
    const int32_t min_x =
        ((s_start_page > 0) ? (s_start_page - 1) : 0) * s_page_w;
    const int32_t max_x =
        ((s_start_page + 1 < (int32_t)s_page_count) ? (s_start_page + 1)
                                                     : (int32_t)s_page_count - 1) *
        s_page_w;
    int32_t nx = s_start_scroll - dx;
    nx = clamp_i32(nx, min_x, max_x);
    lv_obj_scroll_to_x(s_pager, nx, LV_ANIM_OFF);
    vel_push(p->x);
}

static void consume_v(const lv_point_t *p)
{
    ui_drawer_t *d = s_drawer;
    if (d == NULL) return;
    int32_t ny = s_start_y + (p->y - s_press_y);
    const int32_t lo = (d->closed_y < 0) ? d->closed_y : 0;
    const int32_t hi = (d->closed_y < 0) ? 0 : d->closed_y;
    ny = clamp_i32(ny, lo, hi);
    lv_obj_set_y(d->panel, ny);
    vel_push(p->y);
}

static void handle_release(lv_indev_t *indev, const lv_point_t *p)
{
    int32_t dx = p->x - s_x0;
    int32_t dy = p->y - s_y0;
    const int64_t dt = esp_timer_get_time() - s_t0;
    const int32_t vx = (dt > 0) ? (int32_t)(dx * 1000000 / dt) : 0;
    const int32_t vy = (dt > 0) ? (int32_t)(dy * 1000000 / dt) : 0;

    if (s_phase == PH_PENDING) {
        if (!adjudicate(true, indev, p)) {
            s_phase = PH_IDLE;
            s_drawer = NULL;
            s_drag_end_tick = lv_tick_get();
            return;
        }
    }

    switch (s_phase) {
    case PH_H:
        snap_h(dx, vx);
        break;
    case PH_V:
        snap_v(dx, dy, vx, vy);
        break;
    case PH_EDGE:
        do_edge_back(dx, vx);
        break;
    default:
        break;
    }
    s_drawer = NULL;
    s_drag_end_tick = lv_tick_get();
}

static void gesture_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_event_get_indev(e);
    if (indev == NULL) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_obj_t *obj = lv_event_get_current_target(e);

    switch (code) {
    case LV_EVENT_PRESSED: {
        if (s_phase == PH_ANIM && s_anim_is_pager) {
            lv_anim_del(s_pager, pager_anim_exec);
            s_anim_is_pager = false;
            s_phase = PH_IDLE;
        }
        if (s_phase != PH_IDLE) {
            return;
        }
        const role_t role = role_of(obj);
        if (role == ROLE_NONE) {
            return;
        }
        s_role = role;
        s_src_obj = obj;
        s_phase = PH_PENDING;
        s_did_drag = false;
        s_drawer = NULL;
        s_x0 = p.x;
        s_y0 = p.y;
        s_press_x = p.x;
        s_press_y = p.y;
        s_t0 = esp_timer_get_time();
        s_start_scroll = (s_pager != NULL) ? lv_obj_get_scroll_x(s_pager) : 0;
        s_start_page = page_at(s_start_scroll);
        s_edge_drawer = NULL;
        vel_reset();
        break;
    }

    case LV_EVENT_PRESSING: {
        /* 只要移动超过点击守卫阈值就抑制 CLICKED——即使这次移动最终交给
           列表滚动，也不能让松手时误触发被按住的 tile。 */
        if (abs(p.x - s_x0) > 10 || abs(p.y - s_y0) > 10) {
            s_did_drag = true;
        }
        if (s_phase == PH_PENDING) {
            (void)adjudicate(false, indev, &p);
        }
        if (s_phase == PH_H) {
            consume_h(indev, &p);
        } else if (s_phase == PH_V) {
            consume_v(&p);
        }
        break;
    }

    case LV_EVENT_RELEASED:
    case LV_EVENT_PRESS_LOST:
        handle_release(indev, &p);
        break;

    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 看门狗 / 强制收尾                                                    */
/* ------------------------------------------------------------------ */

void ui_gesture_force_finish(void)
{
    switch (s_phase) {
    case PH_H: {
        if (s_pager != NULL) {
            if (s_pager_instant) {
                s_phase = PH_IDLE;
                lv_anim_del(s_pager, pager_anim_exec);
                lv_obj_scroll_to_x(
                    s_pager,
                    page_at(lv_obj_get_scroll_x(s_pager)) * s_page_w,
                    LV_ANIM_OFF);
            } else {
                const int32_t cur = page_at(lv_obj_get_scroll_x(s_pager));
                pager_anim_start(cur * s_page_w);
            }
        } else {
            s_phase = PH_IDLE;
        }
        break;
    }
    case PH_V: {
        ui_drawer_t *d = s_drawer;
        if (d != NULL) {
            lv_anim_del(d->panel, drawer_anim_exec);
            const bool open =
                drawer_progress_pct(d, lv_obj_get_y(d->panel)) > 50;
            drawer_finalize(d, open);
        } else {
            s_phase = PH_IDLE;
        }
        break;
    }
    case PH_ANIM:
        if (s_anim_is_pager && s_pager != NULL) {
            lv_anim_del(s_pager, pager_anim_exec);
            lv_obj_scroll_to_x(
                s_pager, page_at(lv_obj_get_scroll_x(s_pager)) * s_page_w,
                LV_ANIM_OFF);
            s_anim_is_pager = false;
        }
        if (s_anim_drawer != NULL) {
            lv_anim_del(s_anim_drawer->panel, drawer_anim_exec);
            drawer_finalize(s_anim_drawer, s_anim_drawer_open);
        }
        s_phase = PH_IDLE;
        break;
    default:
        s_phase = PH_IDLE;
        break;
    }
    s_drawer = NULL;
    s_click_guard.pressed = false;
    s_click_guard.moved = false;
    s_click_guard.vertical = false;
    s_click_guard.end_tick = 0;
    s_did_drag = false;
    s_drag_end_tick = 0;
}

static void watchdog_cb(lv_timer_t *t)
{
    (void)t;
    if (s_phase == PH_IDLE || s_phase == PH_ANIM) {
        return;
    }
    lv_indev_t *indev = lv_indev_get_next(NULL);
    if (indev != NULL && lv_indev_get_state(indev) != LV_INDEV_STATE_RELEASED) {
        return;
    }
    ESP_LOGW(TAG, "watchdog: force finish (phase %d)", (int)s_phase);
    ui_gesture_force_finish();
}

/* ------------------------------------------------------------------ */
/* 公共 API                                                            */
/* ------------------------------------------------------------------ */

void ui_gesture_bubble_events(lv_obj_t *obj)
{
    if (obj == NULL) return;
    lv_obj_add_flag(obj, LV_OBJ_FLAG_EVENT_BUBBLE);
    const uint32_t count = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < count; i++) {
        ui_gesture_bubble_events(lv_obj_get_child(obj, (int32_t)i));
    }
}

static void attach_handlers(lv_obj_t *obj)
{
    if (obj == NULL) return;
    lv_obj_add_flag(obj, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_event_cb(obj, gesture_cb);
    lv_obj_add_event_cb(obj, gesture_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(obj, gesture_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(obj, gesture_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(obj, gesture_cb, LV_EVENT_PRESS_LOST, NULL);
}

void ui_gesture_init(lv_obj_t *root)
{
    s_root = root;
    s_main_screen = root;
    s_phase = PH_IDLE;
    s_anim_is_pager = false;
    s_anim_drawer = NULL;
    s_drawer = NULL;
    s_pager = NULL;
    s_drawer_opening = false;
    s_did_drag = false;
    s_drag_end_tick = 0;
    memset(&s_click_guard, 0, sizeof(s_click_guard));
    memset(s_drawers, 0, sizeof(s_drawers));
    memset(s_edges, 0, sizeof(s_edges));
    if (s_watchdog == NULL) {
        s_watchdog = lv_timer_create(watchdog_cb, G_WATCHDOG_MS, NULL);
    }
    ESP_LOGI(TAG, "gesture router ready");
}

void ui_gesture_attach_pager(lv_obj_t *pager, int32_t page_w, uint32_t page_count)
{
    s_pager = pager;
    s_page_w = (page_w > 0) ? page_w : 1;
    s_page_count = (page_count > 0) ? page_count : 1;

    lv_obj_set_scroll_dir(pager, LV_DIR_NONE);
    lv_obj_clear_flag(pager, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(pager, LV_OBJ_FLAG_SCROLL_ELASTIC);
    attach_handlers(pager);
    ui_gesture_bubble_events(pager);
    ESP_LOGI(TAG, "pager attached (w=%d, pages=%u)", (int)s_page_w,
             (unsigned)s_page_count);
}

void ui_gesture_pager_scroll_to(uint32_t page, bool anim)
{
    if (s_pager == NULL) return;
    if (page >= s_page_count) page = s_page_count - 1;
    const int32_t target = (int32_t)page * s_page_w;
    if (anim && !s_pager_instant) {
        pager_anim_start(target);
    } else {
        lv_anim_del(s_pager, pager_anim_exec);
        lv_obj_scroll_to_x(s_pager, target, LV_ANIM_OFF);
        s_phase = PH_IDLE;
        pager_page_changed();
    }
}

void ui_gesture_pager_set_instant(bool instant)
{
    s_pager_instant = instant;
}

void ui_gesture_pager_set_drawer_page(int32_t page)
{
    s_pager_drawer_page = page;
}

void ui_gesture_pager_set_page_cb(void (*cb)(uint32_t page, void *ctx),
                                  void *ctx)
{
    s_pager_page_cb = cb;
    s_pager_page_ctx = ctx;
}

ui_drawer_t *ui_gesture_drawer_create(lv_obj_t *screen, lv_obj_t *panel,
                                      int32_t closed_y)
{
    for (uint8_t i = 0; i < G_DRAWER_MAX; i++) {
        ui_drawer_t *d = &s_drawers[i];
        if (d->valid) continue;
        memset(d, 0, sizeof(*d));
        d->valid = true;
        d->screen = screen;
        d->panel = panel;
        d->closed_y = closed_y;
        lv_obj_add_flag(panel, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
        lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        attach_handlers(panel);
        return d;
    }
    ESP_LOGE(TAG, "drawer slots exhausted");
    return NULL;
}

void ui_gesture_drawer_set_ensure(ui_drawer_t *d, void (*ensure)(void *ctx),
                                  void *ctx)
{
    if (d == NULL || !d->valid || ensure == NULL) return;
    d->ensure = ensure;
    d->ensure_ctx = ctx;
}

static void open_obj_delete_cb(lv_event_t *e)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    ui_drawer_t *d = (ui_drawer_t *)lv_event_get_user_data(e);
    if (d == NULL || !d->valid) return;
    for (uint8_t i = 0; i < d->open_obj_count; i++) {
        if (d->open_obj[i] == obj) {
            for (uint8_t j = i; j + 1 < d->open_obj_count; j++) {
                d->open_obj[j] = d->open_obj[j + 1];
            }
            d->open_obj[--d->open_obj_count] = NULL;
            break;
        }
    }
}

void ui_gesture_drawer_bind_open(ui_drawer_t *d, lv_obj_t *obj)
{
    if (d == NULL || obj == NULL || !d->valid) return;
    for (uint8_t i = 0; i < d->open_obj_count; i++) {
        if (d->open_obj[i] == obj) return;
    }
    if (d->open_obj_count >= G_OPEN_TRIGGERS) {
        ESP_LOGW(TAG, "open trigger slots exhausted");
        return;
    }
    d->open_obj[d->open_obj_count++] = obj;
    attach_handlers(obj);
    lv_obj_add_event_cb(obj, open_obj_delete_cb, LV_EVENT_DELETE, d);
}

void ui_gesture_drawer_bind_close(ui_drawer_t *d, lv_obj_t *obj)
{
    if (d == NULL || obj == NULL || !d->valid) return;
    attach_handlers(obj);
    ui_gesture_bubble_events(obj);
}

void ui_gesture_drawer_show(ui_drawer_t *d)
{
    if (d == NULL || !d->valid || s_phase != PH_IDLE) return;
    lv_obj_t *host = lv_screen_active();
    if (host == NULL) host = s_main_screen;
    if (host == d->screen) return;
    if (d->ensure != NULL) {
        d->ensure(d->ensure_ctx);
        d->ensure = NULL;
    }

    s_click_guard.pressed = false;
    s_click_guard.moved = false;
    s_click_guard.vertical = false;
    drawer_set_host(d, host);
    lv_anim_del(d->panel, drawer_anim_exec);
    lv_obj_set_parent(d->panel, host);
    lv_obj_set_pos(d->panel, 0, d->closed_y);
    lv_obj_move_foreground(d->panel);
    drawer_anim_start(d, true);
}

void ui_gesture_drawer_hide(ui_drawer_t *d)
{
    if (d == NULL || !d->valid || s_phase != PH_IDLE) return;
    if (lv_screen_active() != d->screen) return;

    lv_obj_t *ret = drawer_ret_screen(d);
    lv_anim_del(d->panel, drawer_anim_exec);
    /* 先切回来源 screen 再 reparent：同一调用序列内完成，渲染下帧生效，无黑帧 */
    lv_screen_load(ret);
    lv_obj_set_parent(d->panel, ret);
    lv_obj_set_pos(d->panel, 0, 0);
    lv_obj_move_foreground(d->panel);
    drawer_anim_start(d, false);
}

bool ui_gesture_drawer_is_open(const ui_drawer_t *d)
{
    return d != NULL && d->valid && lv_screen_active() == d->screen;
}

ui_drawer_t *ui_gesture_open_drawer(void)
{
    for (uint8_t i = 0; i < G_DRAWER_MAX; i++) {
        if (ui_gesture_drawer_is_open(&s_drawers[i])) {
            return &s_drawers[i];
        }
    }
    return NULL;
}

void ui_gesture_close_open_drawer(void)
{
    ui_drawer_t *d = ui_gesture_open_drawer();
    if (d != NULL) {
        ui_gesture_drawer_hide(d);
    }
}

void ui_gesture_attach_edge_back(lv_obj_t *screen, bool (*cb)(void *ctx),
                                 void *ctx)
{
    if (screen == NULL || cb == NULL) return;
    edge_reg_t *slot = edge_by_screen(screen);
    if (slot == NULL) {
        for (uint8_t i = 0; i < G_EDGE_MAX; i++) {
            if (!s_edges[i].valid) {
                slot = &s_edges[i];
                break;
            }
        }
    }
    if (slot == NULL) {
        ESP_LOGW(TAG, "edge slots exhausted");
        return;
    }
    slot->valid = true;
    slot->screen = screen;
    slot->cb = cb;
    slot->ctx = ctx;
    attach_handlers(screen);
    ui_gesture_bubble_events(screen);
}

void ui_gesture_detach_edge_back(lv_obj_t *screen)
{
    edge_reg_t *slot = edge_by_screen(screen);
    if (slot != NULL) {
        slot->valid = false;
        slot->screen = NULL;
        slot->cb = NULL;
        slot->ctx = NULL;
    }
}

static void click_guard_cb(lv_event_t *e)
{
    lv_indev_t *indev = lv_event_get_indev(e);
    if (indev == NULL || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) return;

    lv_point_t p;
    lv_indev_get_point(indev, &p);
    switch (lv_event_get_code(e)) {
    case LV_EVENT_PRESSED:
        s_click_guard.x0 = p.x;
        s_click_guard.y0 = p.y;
        s_click_guard.pressed = true;
        s_click_guard.moved = false;
        s_click_guard.vertical = false;
        s_click_guard.end_tick = 0;
        break;
    case LV_EVENT_PRESSING: {
        const int32_t dx = abs(p.x - s_click_guard.x0);
        const int32_t dy = abs(p.y - s_click_guard.y0);
        if (dx > G_CLICK_DEAD_ZONE_PX || dy > G_CLICK_DEAD_ZONE_PX) {
            s_click_guard.moved = true;
            s_click_guard.vertical = dy > dx;
        }
        break;
    }
    case LV_EVENT_RELEASED:
    case LV_EVENT_PRESS_LOST:
        s_click_guard.pressed = false;
        s_click_guard.end_tick = lv_tick_get();
        break;
    default:
        break;
    }
}

void ui_gesture_attach_click_guard(lv_obj_t *obj)
{
    if (obj == NULL) return;
    ui_gesture_bubble_events(obj);
    lv_obj_add_event_cb(obj, click_guard_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(obj, click_guard_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(obj, click_guard_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(obj, click_guard_cb, LV_EVENT_PRESS_LOST, NULL);
}

bool ui_gesture_click_allowed_now(void)
{
    if (ui_gesture_did_drag()) return false;
    if (!s_click_guard.moved) return true;
    if (s_click_guard.pressed) return false;
    if (s_click_guard.end_tick != 0 &&
        lv_tick_elaps(s_click_guard.end_tick) < G_CLICK_SUPPRESS_MS) {
        return false;
    }
    s_click_guard.moved = false;
    s_click_guard.end_tick = 0;
    return true;
}

bool ui_gesture_click_allowed(lv_event_t *e)
{
    lv_indev_t *indev = lv_event_get_indev(e);
    if (indev == NULL || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) {
        return true;
    }
    return ui_gesture_click_allowed_now();
}

bool ui_gesture_is_active(void)
{
    return s_phase != PH_IDLE;
}

bool ui_gesture_is_vertical_drag(void)
{
    return s_phase == PH_V;
}

bool ui_gesture_is_vertical_motion(void)
{
    return s_phase == PH_V ||
           (s_click_guard.pressed && s_click_guard.moved && s_click_guard.vertical);
}

bool ui_gesture_did_drag(void)
{
    /* 动态重建的控件可能没有 EVENT_BUBBLE，导致 PRESSED 没被路由器看到；
       拖拽结束后超过 400ms 自动失效，避免永久抑制点击。 */
    if (s_did_drag &&
        (s_drag_end_tick == 0 || lv_tick_get() - s_drag_end_tick > 400)) {
        s_did_drag = false;
    }
    return s_did_drag;
}
