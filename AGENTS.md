# SakuraPod 开发规范（AGENTS.md）

## 构建与环境

```bash
source /home/sakura/.espressif/tools/activate_idf_v6.1.sh
cd ~/sakura-pod
rm -f sdkconfig sdkconfig.old      # 只有改了 sdkconfig.defaults / Kconfig / 分区表时
idf.py reconfigure
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

- **不要手改 `sdkconfig` / `sdkconfig.old`**：所有配置写 `sdkconfig.defaults`，改完按上面
  `rm sdkconfig* && idf.py reconfigure`。
- 用 menuconfig 改过配置后执行 `idf.py save-defconfig` 回写 defaults。
- 串口：`/dev/ttyACM0`（115200）。烧录会重启设备，操作前确认用户不在做别的事。
- 分区表改动后必须整片 flash；`assets` 偏移保持不变时字体不用重刷。
- 完整固件（发给别人/新设备整片烧录）：执行 `./build_full_fw.sh`（或复用现有 build：
  `SKIP_BUILD=1 ./build_full_fw.sh`），生成 `build/sakura-pod-full.bin`（16MB 合并镜像，
  含 bootloader/分区表/app/assets 字体，从 `0x0` 烧录）；整片烧录命令：
  `python -m esptool --chip esp32s31 -p /dev/ttyACM0 -b 460800 write-flash 0x0 build/sakura-pod-full.bin`。

## 分层与依赖方向

```
main/core/api/        统一业务接口（app 只 include "core/api/pod.h"）
main/core/hardware/   显示/触摸/RTC/SD/电源/音频（只依赖 IDF 驱动）
main/core/storage/    config_store / pldata / playlist / fs_scan
main/core/player/     player_controller（播放状态机）
main/core/music/      元数据/封面解析
main/core/ui/         UI 底座（见下）
main/main.cpp         唯一装配入口
```

依赖只能单向：`ui → api → hardware/player/storage`，`main → 全部`。
**页面代码禁止直接 include `driver/*`、`nvs.h`、`esp_partition.h`。**

## UI 底座

| 模块 | 职责 |
|---|---|
| `ui_gesture` | **唯一**触摸仲裁：横向翻页 / 纵向抽屉 / 左边缘返回 / 点击抑制 |
| `ui_page` | 页面栈（screen + 内容容器 + 生命周期），push/pop 过渡 |
| `ui_shell` | 主屏壳：音乐首页（系统唯一首页）+ 控制中心/应用列表抽屉 |
| `ui_status_bar` | 旧全局状态栏（已不再创建；音量改用 toast） |
| `ui_header` | **当前**统一标题栏：左上页面名，右上 WiFi/电量/时间（`ui_header_create`） |
| `ui_app` | 应用入口注册表（id/名称/图标/渐变色/页面） |
| `ui_widget` | card/tile/row/button/slider/switch/label/dots/渐变圆图标；`ui_clickable_bind` 统一点击入口 |
| `ui_vlist` | 窗口化滚动列表（几千条也只用 ~10 个行对象） |
| `ui_toast` | 轻提示 |
| `ui_theme` | 颜色/圆角/间距 token 与共享样式 |

### 手势不变量（改 UI 前必读）

1. **同一时刻只能有一个手势仲裁者**。不要在新对象上另挂
   `PRESSED/PRESSING/RELEASED` 处理滑动；需要新手势能力时扩展 `ui_gesture`。
2. `ui_gesture` 的挂载对象必须加 `LV_OBJ_FLAG_PRESS_LOCK`（内部已做）；
   页面内的普通行/按钮由 `ui_clickable_bind()` 负责点击，不需要自行改手势标志。
3. 横向翻页跟手位置必须夹在 `[(page-1)*w, (page+1)*w]`；松手目标只能是
   `start_page ± 1`，**不允许用当前位置反算页号**（会跳页）。
4. **所有可点击项统一走 `ui_clickable_bind(obj, cb)`**，禁止直接
   `lv_obj_add_event_cb(..., LV_EVENT_CLICKED, ...)`。包装器调用统一手势判定；
   页面探针/抽屉路由负责记录 `10px` 位移。`ui_page_open()` 自动给页面挂探针，
   新增独立 screen 时必须调用 `ui_gesture_attach_click_guard()`；主屏/抽屉可由
   主屏探针与事件冒泡覆盖。
   `ui_clickable_bind` 的事件 user_data 已用于保存回调，回调内不要调用
   `lv_event_get_user_data()`，页面数据继续用 `lv_obj_get_user_data()`。
   `ui_init()` 会给主屏挂页面探针，`ui_page_open()` 给每个页面挂探针。
   滑块和开关由 `ui_widget` 内部做纵向拖动回滚，不要套点击包装；索引栏、
   画圈按钮、输入键盘属于连续手势白名单。`ui_vlist` 内部已调用
   `ui_gesture_click_allowed()`。
5. 返回统一为**屏幕左边缘（x ≤ 32px）向右滑**；**不要添加左上角返回按钮**。
   抽屉同样支持左边缘右滑关闭。
6. 竖向抽屉只在列表已经滚到边界时才接管拖动（列表优先）。
7. 抽屉打开触发区绑定到 `ui_gesture_drawer_bind_open()`；面板自动绑定关闭。

### 新增一个应用

1. 写页面构建函数：

```c
static void foo_build(ui_page_t *page, void *arg)
{
    lv_obj_t *parent = ui_page_content(page);
    ui_label(parent, "标题", ui_font_title(), UI_COLOR_TEXT);
    /* 内容从 y≈70 开始；不需要返回按钮 */
}

const ui_page_desc_t foo_page_desc = {
    .id = "foo", .title = "Foo", .build = foo_build,
};
```

2. 在 `ui_app.c` 的 `k_apps[]` 里加一行：

```c
{ "foo", "Foo", LV_SYMBOL_EDIT, 0x3B82F6, 0x06D4E0, &foo_page_desc },
```

3. 需要硬件能力时只调用 `core/api/pod.h`（电量/音频/文件/时间/Toast）。

### 页面生命周期

- `build` 在 LVGL 任务、持锁上下文执行；只建对象，不做阻塞 I/O。
- 文件/解码/扫描放到 `task_create_psram_stack()` 创建的后台任务。
- `on_exit` 释放定时器；`on_destroy(arg)` 释放 `arg`，不要依赖控件。

## 音乐 App / 首页

- 音乐首页是系统唯一首页（无表盘），全屏、无 header：封面 240、标题 32px
  内容字体、作者 24px、进度条在按钮上方、左右时间、透明控制按钮。
- 仅首页允许下拉控制中心/上滑应用列表；其他音乐子页上下滑不打开抽屉。
- 应用列表只剩设置/关于/小说/密钥/文件/副屏（WiFi 入口已移除）。
- 文件夹/歌曲页均 100px 双行；歌曲第二行是内嵌 ARTIST，缺失时隐藏。
- 歌曲显示顺序按首字母分组排序，只生成显示映射；播放/文件夹顺序不变。
- 右侧索引栏仅歌曲页：A-Z/#，按下/拖动跳转；当前字母只高亮文字色。
- 右下圆钮 72：按住画圈快速翻页（12 点灰环指示）；下中“当前播放”胶囊定位。
- `ui_vlist` 采用稳定行绑定：行槽记录 row_idx，滚动只回收离开视口的行；
  点击用 row_idx 回传，不能从 y 反算。滚动/300ms 内点击忽略，左右滑手势也
  不触发点击。列表副标题固定 CLIP，仅标题允许循环滚动。
- 歌曲列表滚动位置按文件夹保存/恢复；文件夹页计数不变时不重建列表。
  离开首页时暂停首页标题/作者 marquee 和进度刷新，减少重绘。

## 曲库缓存 / 标签 / 读音

- `playlist_song_entry_t` = 16B：name/path/title/artist/index_letter；
  `PLAYLIST_STORE_VERSION=6`，版本不匹配自动重建一次。
- 扫描期由 `core/music/tag_reader.c` 解析 MP3 ID3v2/ID3v1、FLAC/OGG Vorbis
  Comment 的 TITLE/ARTIST；无标签 title=去扩展名文件名、artist 空。
- 不再读取 `.npd`；`song_meta` 模块已删除。
- `core/text/translit.c`：英文首字母、韩文罗马字算法 + 姓氏表、日文假名/
  Unihan 汉字读音 + 常见姓氏/地名、中文拼音表 + 多音字姓氏覆盖；
  `translit_han_data.c` 由 pypinyin + Unihan 生成（约 0.2MB flash）。
- 扫描/标签缓冲、目录指针数组必须放 PSRAM，内部 RAM 留给 SDMMC DMA；
  标签缓冲有长度上限，ID3 帧长为 0 要立即退出。
- 全量扫描 2000 首约 3~5 秒：`core/storage/fat_fast.c` 每目录一次性建
  簇号索引（FAT 取 SFN、exFAT 取 `fs->dirbuf`），手动 FIL + `funopen`
  绕过 fopen 的 O(n²) 目录线性查找；标签解析只读头部小窗口。
  之后直接 mmap 复用。扫描期文件夹/歌曲页显示「正在扫描曲库… N 首」。

## 硬件与统一 API

- 引脚集中在 `core/hardware/board_pins.h`（新增驱动必须引用它，不要再散落 `GPIO_NUM_x`）。
- I²C0（47/48）：CST820 触摸、PCF85063A RTC(0x51)、AXP2101 PMU(0x34)。总线由
  `touch_init()` 创建，其他驱动用 `touch_get_i2c_bus()`。
- I²C1（54/55）：CS43131 DAC(0x30)，RST=53。
- I²S1：BCLK=52、WS=51、DOUT=50；DAC 板载晶振，MCLK 不接。
- SDMMC 4-bit：CLK=24、CMD=25、D0~D3=20~23，挂载点 `/sdcard`。
- AXP2101 IRQ=49；下按键 GPIO61。

`pod` API 约定：

- `pod_power_battery()` / `pod_time_get()` 只读缓存，O(1)，任意任务可调。
- `pod_audio_*` 可跨任务；首次调用懒加载 I2S/DAC。
- `pod_fs_*` 可跨任务；目录迭代用 `pod_dir_open/read/close`，避免每次 malloc。
- `pod_ui_*` **必须**在 LVGL 任务（持锁）里调用。
- getter 不分配内存；缓冲区由调用方提供。


## 视觉规范（全项目统一）

- **背景纯黑 + 灰阶层级**：`BG #000000`、`SURFACE #141414`、
  `SURFACE_2 #232323`、`ACTIVE #333333`、`TEXT #FFFFFF`、`TEXT_2 #A0A0A0`、
  `TEXT_3 #6C6C6C`。图标、强调色、状态色可以用彩色（背景不要用彩色）。
- **禁止渐变色**：图标圆、封面占位、按钮一律纯色。唯一例外是音乐首页
  背景：按封面主色生成的抖动渐变图（460×460，一次生成，不逐帧计算）。
- **页面左右边距**：所有页面内容区左右边距统一用 `UI_PAGE_PAD_X`（16px）。
  页面最外层滚动/列表容器设置 `pad_left/pad_right = UI_PAGE_PAD_X`，
  内容宽度用 `UI_SCREEN_W - 2 * UI_PAGE_PAD_X`；**禁止写死 2/20/24 等自定义值**。
- **列表/菜单主标题字体**：统一用 `ui_font_row_title()`（32px，等同
  `ui_font_title()`）；设置页「关于本机」、应用列表应用名等都用它，
  **不要退回 `ui_font_body()`**；正文/副文本仍用 body/caption。
- **页面标题栏**：高 56，左上页面名，右上时间（`ui_header_create`）。
  `ui_page_open` 会自动加；应用列表、控制中心也使用同一个组件。
  标题栏右侧状态区从右往左依次为：电量（图标+百分比，≤20% 黄、≤10% 红）、
  WiFi（仅连接时显示 `LV_SYMBOL_WIFI`）、时间；左侧标题宽度上限 236，
  超长循环滚动。不要重新引入 `ui_top_bar`（已删除）。
- **菜单行**：100 高、圆角 24、左右 16、间距 12；左侧 56 圆形图标 +
  32px 标题 + 右侧箭头（`ui_menu_row`）。
- **配置行**：100 高、圆角 24；第一行 32px 标题，第二行 20px 数值
  （`ui_config_row`）；开关用 `ui_toggle_row`。
- **页面切换**：进入/返回**不要平移动画**，直接切换；音乐 4 页容器拖动时
  画面不跟手，松手直接跳页（`LV_ANIM_OFF`）；只有控制中心/应用列表抽屉保留动画。
- **页面关闭必须异步删 screen**（`lv_obj_delete_async`）：边缘返回回调运行在
  screen 自己的事件里，同步 `lv_obj_delete` 会 use-after-free 导致重启。
- **返回路径**：从应用列表进入的页面，返回时回到应用列表（`ui_page`
  记录 base screen），不是永远回首页。
- 音乐 App 是系统首页：`文件夹(0) ← 歌曲(1) ← 首页(2) → 播放设置(3)`；
  首页右滑进歌曲、再右滑进文件夹，左滑进设置；无播放时首页右滑先到文件夹。
  旧的音乐下滑菜单已移除，重新扫描在播放设置页。
- 控制中心：WiFi **长按进入连接页**，短按开关；开启瓷砖文字为白色；
  每秒刷新真实 WiFi/音量/亮度/电量状态。

## 电源 / 按键 / 盲操 / 关机

| 模块 | 文件 | 说明 |
|---|---|---|
| 按键采集 | `core/hardware/power/button_service.c` | 上键=PMU PWRON，下键=GPIO61；5ms 轮询、去抖、长按/双键 |
| 按键映射 | `core/utils/key_handler.c` | 亮屏：上/下短按调音量，下键长按 -10，上键长按关机，双键息屏；息屏：上=播放/暂停，下=下一曲，下长按=上一曲，双键亮屏 |
| 电源服务 | `core/utils/power_service.c` | 亮屏 320MHz / 息屏 80MHz（播放中 160MHz）固定调频、触摸活动统计、自动息屏、亮/息屏重活 |
| 盲操 | `core/utils/blind_op.c` | 息屏后独立触摸轮询（不经过 LVGL）：双击播放/暂停、左右切歌、上下调音量、中心圆防误触 |
| 睡眠定时 | `core/utils/sleep_timer.c` | 到点暂停播放 + 息屏；最后 30 秒音量渐降；清醒感知加时 |
| 关机 | `core/utils/fake_shutdown.c` | 显示“正在关机…”→保存播放位置/配置→停播→挂起 LVGL→卸载 SD→AXP2101 软关机 |

规则：

- 息屏/亮屏的重活必须走 `deep_worker_call()`（内部 12KB 栈）；**`deep_worker_init()` 必须在
  app_main 早期调用**，否则会回退到小栈执行全屏重刷并爆栈卡死。
- 息屏顺序：`display_sleep_enter()` → `lvgl_port_suspend()` → 80MHz（播放中 160MHz）→ 按需 `blind_op_start()`。
- 亮屏顺序：`blind_op_stop()` → 320MHz → `ui_gesture_force_finish()` + `display_sleep_exit()` +
  `lv_obj_invalidate` + `lv_refr_now` + 恢复亮度 → `lvgl_port_resume()`。
- 息屏期间禁止在 PSRAM 栈任务里写 Flash（会触发 cache freeze 断言）；需要写 NVS 时用
  `deep_worker_call()`。
- `CONFIG_PM_ENABLE=y` 是调频前提；`CONFIG_POD_POWER_SELFTEST=y` 可开机自测息屏/亮屏/盲操。


## 配置持久化（统一入口）

- 小配置全部走 NVS：底层 `config_store_*`，应用层用 `core/api/pod_config.h`
  （`pod_config_get_str/int/bool/blob`）。键名 1~15 字符，建议短前缀：
  `wifi_ssid`、`wifi_pass`、`radio_wifi`。
- 大文件（播放列表、封面缓存）放 TF 卡 / `pldata` 分区，**不要塞 NVS**（只有 24KB）。
- 已接入的持久化：亮度、音量、WiFi SSID/密码/开关、应用布局、
  盲操、睡眠定时、自动息屏、电池保护、上次歌曲 + 播放秒数 + 是否在播。
- 播放进度：每 30s、暂停/停止、关机前落盘；开机恢复歌曲并 seek 到上次位置。
- `net_infra_restore_saved()` 在 UI 首帧后恢复 WiFi 开关。

## 副屏 App（USB 扩展屏）

- 应用列表「副屏」→ 启动后视频流独占屏幕：**不经过 LVGL**，硬件 JPEG 解码后
  直接 `display_draw_frame_raw()` 写面板；同时暂停音乐，
  `power_service_set_hold_awake(true)` 禁止自动息屏、暂定睡眠定时。
- 上键（PMU 电源键短按）退出：`key_handler` 看到 `uext_screen_is_active()`
  就把上键改成退出，屏蔽上键长按关机与双键息屏；下键仍调音量。
- USB：设备伪装 VID 0x303A/PID 0x2987，Product 字符串
  `R480x480_Ejpg6_Fps30_Bl128` 告诉 Windows IDD 驱动分辨率/质量/帧率/单帧上限。
  驱动的模式表是固定的，460×460 不在表内，所以上报 480×480，再借面板
  480×480 GRAM 的 X_GAP=10 居中裁成可见 460×460。固件只接受 480×480；
  驱动会优先读服务级注册表覆盖值（`xfz1986_usb_graphic\Parameters\udisp`），
  旧值若是别的分辨率会一直丢帧，需在 Windows 端删除该值。
- FIDO 与本 App **共用唯一 USB OTG**：进入时卸掉 FIDO 的 TinyUSB 栈，退出时把
  保存的 `tinyusb_config_t` 原样装回（Windows 重新枚举）。pico-keys-sdk 的
  `tud_vendor_*` 回调在 main/CMakeLists.txt 里用编译宏改名成 `picokeys_*`，
  TinyUSB 的调用落到 `uext_usb.c` 的同名强符号上做分流。
- ESP32-S31 的 `TUD_OPT_HIGH_SPEED` 恒为 1，即使工程 Kconfig 选 FS 也必须
  同时提供 FS/HS configuration descriptor + device qualifier。
- 一帧 480×460×2 = 441600B 按 64 字节对齐，配合
  `io_config.flags.psram_dma_direct` 让 SPI DMA 直读 PSRAM，避免内部 bounce。
- 详见 `docs/uext-screen.md`。

## 无线连接页

统一结构（参考手机 WLAN 页）：总开关 → 已连接/已保存列表 → 附近的 XX
（持续扫描，左边名称/右边信号）→ 其他设置。

- `app_wifi`：进入页面**不自动开启 WiFi**，由用户点总开关；开启后持续扫描；
  已连接/已保存最多两行；附近列表点击进入「网络详情」页，可连接/取消保存；
  退出页面停止扫描，开关状态保留。
- 自动化测试开关：`core/net/net_infra.h` 的 `NET_AUTO_ENABLE_ON_PAGE`（默认 0）
  置 1 后，进入 WiFi 页面会自动开启 WiFi 并开始扫描；正式固件保持 0。
- 扫描过程中**不清空列表**，完成后再整体替换；退出页面停止扫描。
- WiFi 开启时内存策略：LVGL 对象全吃 PSRAM、绘制缓冲按 /10 → /12 → /16 回退，
  为 WiFi 和 I2S 保留足够内部连续 DMA。
- LVGL 与音频解码/渲染固定 Core1；WiFi 协议栈固定 Core0。不要把音频任务放回
  Core0：WiFi 驱动任务 prio 23 的连接/扫描突发会饿死 I2S 喂数据（DMA 仅约
  48ms 余量），表现为开 WiFi 播放卡顿。
- 上电恢复 WiFi 开关在 `net_infra_restore_saved()`，必须发生在 UI 首帧之后。

## 网络日志使用指南（WiFi/UDP 推送）

适用于不方便使用串口的时候（如调试FIDO通行密钥应用需要usb连接OTG的时候）

设备把 `ESP_LOG` 经 WiFi UDP 推到电脑，`~/netlog-web` 接收后在浏览器或命令行查看。
只读，不向设备发送控制指令。

### 设备端

1. 先连接 WiFi（网络日志不会自动开启 WiFi）。
2. 设置页打开「网络日志」开关（位于「电池保护」之后、「WiFi」之前）。
   - 关闭显示「关闭」；开启显示「推送至 192.168.1.50」。
   - 状态写入 NVS（`netlog_on`），关机重启后保持；打开后无需重启。
3. 仅当「开关开启 && WiFi 已连接 && IP 有效」时才发送。
4. 设备空闲时约每 10 秒一条 `net_infra`，属正常。

默认目标 `192.168.1.50:8765`。改目标：编辑 `sdkconfig.defaults` 的
`CONFIG_POD_NETLOG_HOST` / `CONFIG_POD_NETLOG_PORT`，然后：

```bash
cd ~/sakura-pod
rm -f sdkconfig sdkconfig.old
idf.py reconfigure
idf.py build
idf.py -p /dev/ttyACM0 flash
```

### 接收端

直接监听 UDP

```bash
nc -u -l -k 8765
```

### 故障排查

- 接收端 `total` 不增长：检查设备 WiFi、开关是否显示「推送至 ...」、
  目标 IP 是否为接收机、`CONFIG_POD_NETLOG_PORT` 与 `UDP_PORT` 是否一致、
  Windows 防火墙是否放行 UDP 8765 / TCP 3000、WSL2 是否 mirrored。
- 浏览器空白：`Ctrl+Shift+R` 强制刷新；F12 看 Console；
  `/app.js` 的 Content-Type 应为 `application/javascript`。
- `online:false` 但日志在增加：正常，`online` 只统计最近 5 秒。

### 维护约束

- 模块 `main/core/net/net_log.c/.h`；`esp_log_set_vprintf()` 捕获 `ESP_LOG`，
  UART 原样保留；固定槽 32×256B 内部 RAM，Core0/prio 3/4KB 栈；
  单包 ≤1200B、20ms 聚合；只转发 `ESP_LOG`，不转发裸 `printf`。
- `sendto` 失败重试 4 次、仍失败计数丢弃，发送间隔 2ms；WiFi 断开关闭 socket。
- 新增设置页文案后重跑 `bash tools/gen_ui_fonts.sh`。

## 定制输入键盘

- `core/ui/ui_input.c`：460 全宽、按住滑动选键、右上角 112×112 白底黑字
  正方形悬浮预览、松手提交；支持字母/大写/符号、空格/删除/取消/确定。
- 预览框全程只更新文字，不隐藏/销毁，避免滑动过程闪烁；白框无边框/阴影。
- 删除/取消/确定是独立大键（底部两行大按钮），不要挤在字母行里。
- 只在 `lv_layer_top` 上操作；键盘根对象必须 `PRESS_LOCK`。
- **任何 LVGL 对象创建/修改都必须在 LVGL 锁内**（包括调试自测代码），
  锁外并发会随机触发 tlsf 堆断言。

## 字体

- UI 字体：`bash tools/gen_ui_fonts.sh`（字符集自动从 `main/core/ui/**/*.c`
  与 `main/core/api/*.c` 字符串提取）。
- 音乐列表：`bash tools/gen_content_font.sh`，输入是
  `assets/fonts/playlist_charset.txt`（由 `CONFIG_POD_FONT_CHARSET_DUMP`
  从 pldata 导出）+ UI 文案；生成 `ui_font_content_24.c`（约 2160 字，+290KB）。
- 动态内容字体：`ui_font_content()` 24px、`ui_font_content_small()` 20px
  使用曲库字符集烘焙位图（`ui_font_content_20/24.c`），缺字才回退 TinyTTF；
  `ui_font_content_title()` 32px 为 TinyTTF。系统字体 fallback 保持 Montserrat；
  **不要**把 TinyTTF 设为全局 fallback。

## 音乐曲库缓存 / 封面

- pldata 头部保存 card_id + 曲库指纹 + 文件数；进入音乐 App 时比对，
  一致则直接 mmap 复用，不再扫描 SD（日志 `playlist cache reused`）。
- 封面：`cover_art_find()`（内嵌 ID3/FLAC PICTURE/OGG/目录 cover.jpg）→
  `cover_jpeg_decode()`（硬件 JPEG 优先）→ PSRAM 图片，后台任务解码，
  LVGL 任务应用；切歌/退出释放旧图。

## 内存规则

- PSRAM：LVGL 对象溢出、音频 PCM 环形、解码任务栈（64KB）、扫描缓冲、封面。
- 内部 RAM：DMA 缓冲、I2S DMA、LVGL 绘制缓冲、实时任务栈。
- **不要开启 `CONFIG_LV_ATTRIBUTE_FAST_MEM_USE_IRAM`**（全量约 38 KiB IRAM）。
  若后续滚动明显退化，只对 1~2 个最热 blend 函数单独加 `IRAM_ATTR`，不要全局回退。
- 大型非 DMA/非 ISR 应用缓存（封面缓存、播放窗口、扫描结果）优先用
  `heap_caps_calloc(..., MALLOC_CAP_SPIRAM)`；静态名可用指针别名保持调用点不变。
  **不要用 `EXT_RAM_BSS_ATTR`**：与当前 PSRAM XIP 链接布局冲突。
- 以下必须留内部 RAM：`net_ctrl` 栈/命令与事件队列、休眠 retention 表、
  音频 `s_pcm` 与 `s_receipts`、DMA 直读缓冲。
- LVGL 绘制缓冲优先 `V_RES/10` 双缓冲（约 83 KiB），回退顺序 `/12 → /16`；
  WiFi 开启时 DMA 连续块不足会自动降档，不要移除回退。
- 大列表必须用 `ui_vlist`，不要为每条数据创建一个 `lv_obj`。
- 扫描期标签缓冲/目录指针/文件名放 PSRAM，避免挤占 SDMMC DMA 所需的内部大块；
  发现 `allocate_dma_buf: not enough mem` 优先查这里。
- 播放列表 4MB 分区 **mmap**，不要读进堆。
- 系统 UI 只用 `tools/gen_ui_fonts.sh` 生成的 2bpp 位图字体；动态内容
  （歌名/小说）用 `ui_font_content()`（assets 分区的 TinyTTF）。
  **不要**把 TinyTTF 接到系统字体的全局 fallback：图标和缺字会走运行时栅格化，
  实测全屏滚动帧率从 ~30fps 掉到 10fps 级。
- 新增文案后必须重跑 `bash tools/gen_ui_fonts.sh`（字符集自动从源码提取）。

## 分区与字体

- `partitions.csv`：`assets` 0x410000/0x7F0000，`pldata` 0xC00000/0x400000。
- `pldata` 必须是 64KB 对齐、64KB 整数倍，且放在表末尾。
- `assets` 分区放 Noto CJK TTF（TinyTTF 内容类应用备用），偏移不变时不用重刷。

## TH08 弹幕引擎（components/danmaku）

- 旧网页移植引擎已整体移入 `archive/legacy-th08/`，不参与构建；新引擎
  不 include 任何旧 th08 代码。
- 分层：`components/danmaku` 纯游戏引擎（渲染/逻辑/ECL），
  `main/core/apps/danmaku` 负责面板接管/触摸/音频/NVS；引擎不依赖 LVGL。
- 渲染：460×460 RGB565 直写，双缓冲异步 QSPI；背景、暗化标题背景、
  HUD 条、Logo 在启动时复制进 PSRAM。**不要让渲染每帧从 flash 读大图**。
- 弹幕按 y 排序绘制；`gfx_fill_blend` 每像素约 100ns，全屏混合 ≈22ms，
  只用于暂停/游戏结束覆盖层，不要放进菜单/标题的每帧路径。
- 逻辑固定 60Hz，渲染可掉帧但不能改变游戏速度；帧率日志
  `I (dm_session) fps=.. render=..us`。
- 游戏任务固定 Core0（音频渲染在 Core1）；BGM 流缓冲必须放 PSRAM
  （内部 RAM 要留给 I2S DMA，否则 `wired start failed: ESP_ERR_NO_MEM`）。
- 资源包 `components/danmaku/assets/game_pack.bin` 本地生成、不入库，
  可放 `/sdcard/th08/game_pack.bin` 覆盖（优先 SD）。
- ECL：`tools/th08_ecl.py` 负责反汇编/编译；运行时 `dm_ecl.cpp` 只实现
  Stage1 用到的子集。新增关卡时先跑 `hist` 看 opcode，再补运行时。
- 主机模拟器 `tools/sim/dm_sim` 可出全分辨率 PPM，改画面/关卡优先用它，
  不要每次都烧录。

## 提交前自检

- [ ] `idf.py build` 无 error；app 镜像 < 4MB。
- [ ] 启动日志无 `Guru`/`assert`/`task_wdt`/`Out of memory`。
- [ ] 左右快速甩页每次只走一页；首尾页不越界。
- [ ] 左边缘右滑能返回；页面没有返回按钮。
- [ ] 拖动抽屉/列表后松手不会误打开 App。
- [ ] 内部 RAM > 80KB（WiFi 关闭时），`dma largest` > 16KB。
- [ ] 新增中文文案无方框（缺字会回退 16px 或空白）。
