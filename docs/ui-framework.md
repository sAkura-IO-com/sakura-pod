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
- **返回**：屏幕左边缘（x ≤ 32px）向右滑。**没有左上角返回按钮。**
  抽屉也支持左边缘右滑关闭。
- **误触抑制**：页面探针记录 >10px 位移，抽屉/翻页由手势路由置
  `ui_gesture_did_drag()`；所有可点击项必须通过 `ui_clickable_bind()` 注册，
  禁止直接挂 `LV_EVENT_CLICKED`。`ui_init()` 给主屏挂探针，`ui_page_open()`
  给每个页面挂探针；长按、索引栏、画圈按钮和输入键盘保留各自的连续手势逻辑。

## 手势不变量（改 UI 前必读）

1. 不要在新对象上另挂 `PRESSED/PRESSING/RELEASED` 处理滑动；扩展 `ui_gesture`。
2. `ui_gesture` 的挂载对象由内部自动加 `LV_OBJ_FLAG_PRESS_LOCK`；普通点击项
   使用 `ui_clickable_bind()`，不需要自行改手势标志。
3. `.gesture` 采用 `PRESSED → PENDING → H/V/EDGE → 动画` 状态机；
   PENDING 阶段不占用任何全局模式，所以不会互相堵死。
4. 抽屉关闭时，列表优先：`lv_obj_get_scroll_top/bottom()` 还有余量就让列表滚。
5. 手势期间 `s_did_drag=true`，直到下一次 PRESSED 才清零。
6. 普通页面由页面探针记录 10px 位移并抑制 `CLICKED`；滑块和开关由工厂内部
   在纵向手势中回滚原值，索引栏、画圈按钮和输入键盘是连续手势白名单。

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

## 视觉规范

- 背景纯黑 + 灰阶层级：`#000` 背景、`#141414` 卡片、`#232323` 按下态、
  `#333333` 选中态；文字 `#FFFFFF / #A0A0A0 / #6C6C6C`。
- 图标、强调色、状态色允许彩色；所有界面**禁止渐变**，图标圆用纯色。
- 页面标题栏 56px：左上页面名，右上时间。
- 菜单行 100px（56 圆图标 + 32px 文字）；配置行 100px（32px 标题 +
  20px 数值）。圆角 24，左右边距 16，行间距 12。
- 进入/返回页面无平移动画；只有首页 pager 和上/下抽屉有动画。
- 页面关闭用 `lv_obj_delete_async`（边缘返回回调里同步删 screen 会闪退）。
- 动态重建的格子/行必须用 `ui_clickable_bind()` 创建；若新建了容器层级，
  还要对容器调用 `ui_gesture_bubble_events()`，确保按压能冒泡到页面探针。

## 输入键盘

`ui_input_open()` 使用自绘滑动键盘（`core/ui/ui_input.c`）：全宽 460，
按住不松手在键面上滑动，右上角 112×112 白底黑字方框预览当前键，松手提交；
支持字母/大写/符号、空格/删除/取消/确定。密码模式显示为 `*`。
预览框滑动时只更新文字、不隐藏，避免闪烁；删除/取消/确定是独立大键。

## 控制中心

- 顶部统一标题栏（左「控制中心」/ 右时间）；
- 长按 WiFi / 蓝牙瓷砖进入对应连接页，短按开关；
- 开启瓷砖文字为白色；
- 每秒轮询真实状态：

- WiFi/蓝牙瓷砖颜色与文字跟随 `net_infra_get_status()`（已连接/连接中/关闭）；
- 音量滑杆跟随 `pod_audio_volume()`，亮度滑杆跟随 `display_get_brightness()`；
- 拖动中的滑杆不会被轮询覆盖；
- 只保留 WiFi / 蓝牙 / 设置三个瓷砖（勿扰、省电、关于已移除）。

## 音乐 App

- 单页主界面：顶部封面/播放控制/进度，下面可下滑看到菜单行
  「音乐列表」「播放设置」「重新扫描曲库」；
- 音乐列表、播放设置是下一级页面，返回用左边缘右滑；
- 不再使用横向 tabview，避免和全局手势冲突。

## 性能

- 系统 UI 用 2bpp 预烘焙字体，持续全屏滚动约 35fps（QSPI 60MHz）。
- 大列表用 `ui_vlist`：视口内约 7~10 行对象，2000 首歌也不会增加对象数。
- 应用列表图标是“渐变圆 + 字形”，没有位图资源。
- 页面只在打开时创建，退出时删除；抽屉内容常驻。

## 已知限制

- 边缘返回是“判定后滑出动画”，不是跟手拖拽（screen 不能平移）。
- 音乐 App 的封面目前是渐变占位，尚未接入 JPEG 解码显示。
- 应用栈最多 4 层。
