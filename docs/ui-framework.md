# SakuraPod UI 底座（v1.0）

面向 460×460 AMOLED 手表的 LVGL 9.5 UI 框架。纯黑底、大圆角、大触摸目标；
所有触摸手势由**一个**仲裁器统一处理。

## 目录

```
main/core/ui/
  ui.h                  伞头文件（页面/应用只 include 这个）
  ui_core.c             装配：手势 → 页面栈 → 壳 → 状态栏
  ui_gesture.c/.h       唯一手势仲裁：横滑翻页 / 纵向抽屉 / 左边缘返回 / 点击抑制
  ui_page.c/.h          页面栈（screen + 内容容器 + 生命周期）
  ui_shell.c/.h         主屏壳：首页 pager + 控制中心/应用列表抽屉
  ui_status_bar.c/.h    时间 / 标题 / 电量 + 控制中心下拉触发区
  ui_app.c/.h           应用入口注册表
  ui_widget.c/.h        card/tile/row/button/slider/switch/label/dots/渐变圆图标
  ui_vlist.c/.h         窗口化滚动列表（对象数恒定）
  ui_toast.c/.h         轻提示
  ui_theme.c/.h         设计 token + 共享样式
  pages/                首页、控制中心、应用列表
  apps/                 设置、关于、音乐
main/core/api/          统一业务接口（pod.h）
```

依赖方向：`ui → api → hardware/player/storage`。页面代码不允许 include
`driver/*`、`nvs.h`、`esp_partition.h`。

## 导航模型

```
根屏（常驻）
├── 状态栏（顶部 46px，下拉打开控制中心）
├── 首页 pager：[-1 小组件] [表盘] [活动] [快捷]（横向，一次一页）
├── 控制中心抽屉：从顶部盖下来（closed_y = -460）
├── 应用列表抽屉：从底部盖上来（closed_y = +460）
└── 页面栈：应用页从右侧滑入，返回时向右滑出（最多 4 层）
```

- **左右滑**：只翻相邻一页。跟手位置夹在 ±1 页内，松手目标固定
  `start_page ± 1`，绝不按当前滚动位置反算页号。
- **上下滑**：打开/关闭抽屉；抽屉内的竖向列表滚到边界后才由抽屉接管。
- **返回**：屏幕左边缘（x ≤ 24px）向右滑。**没有左上角返回按钮。**
  抽屉也支持左边缘右滑关闭。
- **误触抑制**：任何 >10px 的位移都会置 `ui_gesture_did_drag()`；
  所有可点击回调先判断它，拖动抽屉/列表后不会误开 App。

## 手势不变量（改 UI 前必读）

1. 不要在新对象上另挂 `PRESSED/PRESSING/RELEASED` 处理滑动；扩展 `ui_gesture`。
2. 挂载对象由 `ui_gesture` 自动加 `LV_OBJ_FLAG_PRESS_LOCK`。
3. `.gesture` 采用 `PRESSED → PENDING → H/V/EDGE → 动画` 状态机；
   PENDING 阶段不占用任何全局模式，所以不会互相堵死。
4. 抽屉关闭时，列表优先：`lv_obj_get_scroll_top/bottom()` 还有余量就让列表滚。
5. 手势期间 `s_did_drag=true`，直到下一次 PRESSED 才清零。

## API 速查

### 初始化（app_main、LVGL 锁内）

```c
ui_font_init();                    // 2bpp 位图字体 + TinyTTF 缺字回退
ui_theme_init(lv_display_get_default());
ui_init();                         // 手势/页面栈/壳/状态栏
lv_refr_now(NULL);
```

### 页面

```c
typedef struct {
    const char *id;
    const char *title;
    void (*build)(ui_page_t *page, void *arg);
    void (*on_enter)(ui_page_t *page);
    void (*on_exit)(ui_page_t *page);
    void (*on_destroy)(void *arg);
} ui_page_desc_t;

ui_page_t *ui_page_open(&desc, arg);   // push
bool       ui_page_close(void);        // pop
void       ui_page_close_all(void);
lv_obj_t  *ui_page_content(page);      // 往这里加控件
```

### 应用

在 `ui_app.c` 的 `k_apps[]` 加一行：

```c
{ "foo", "Foo", LV_SYMBOL_EDIT, 0x3B82F6, 0x06D4E0, &foo_page_desc },
```

`page == NULL` 表示占位（灰显不可点）。应用列表会自动生成网格/列表单元，
布局由设置页切换并持久化到 NVS。

### 抽屉 / 触发区

```c
ui_drawer_t *d = ui_gesture_drawer_create(screen, panel, closed_y);
ui_gesture_drawer_bind_open(d, obj);     // 打开触发区（首页 pager/状态栏）
ui_gesture_drawer_show(d);
ui_gesture_drawer_hide(d);
```

### 组件

```c
ui_label / ui_label_wrap / ui_label_marquee
ui_card / ui_tile / ui_row / ui_button
ui_slider / ui_switch / ui_dots
ui_icon_circle(parent, LV_SYMBOL_*, dia, color_a, color_b, font)
ui_vlist_create(parent, w, h, row_h, count, bind_cb, click_cb, ctx)
ui_toast_show("...")
```

### 字号

```c
ui_font_display();  // 160px，表盘数字
ui_font_title();    // 32px
ui_font_body();     // 24px
ui_font_caption();  // 20px
```

位图字体的字符集由 `tools/gen_ui_fonts.sh` 从源码字符串自动提取；
歌曲名/小说等动态内容用 `ui_font_content()`（assets 分区 Noto CJK 的 TinyTTF）。
**不要把 TinyTTF 设为系统字体的全局 fallback**：LV_SYMBOL 图标和缺字会逐帧
走运行时栅格化，实测会把全屏滚动从 ~30fps 拖到 10fps 级。

## 性能

- 系统 UI 用 2bpp 预烘焙字体，持续全屏滚动约 35fps（QSPI 60MHz）。
- 大列表用 `ui_vlist`：视口内约 7~10 行对象，2000 首歌也不会增加对象数。
- 应用列表图标是“渐变圆 + 字形”，没有位图资源。
- 页面只在打开时创建，退出时删除；抽屉内容常驻。

## 已知限制

- 边缘返回是“判定后滑出动画”，不是跟手拖拽（screen 不能平移）。
- 音乐 App 的封面目前是渐变占位，尚未接入 JPEG 解码显示。
- 应用栈最多 4 层。
