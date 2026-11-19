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
| `ui_shell` | 主屏壳：首页 pager + 控制中心/应用列表抽屉 |
| `ui_status_bar` | 时间 / 标题 / 电量；顶部下拉打开控制中心 |
| `ui_app` | 应用入口注册表（id/名称/图标/渐变色/页面） |
| `ui_widget` | card/tile/row/button/slider/switch/label/dots/渐变圆图标 |
| `ui_vlist` | 窗口化滚动列表（几千条也只用 ~10 个行对象） |
| `ui_toast` | 轻提示 |
| `ui_theme` | 颜色/圆角/间距 token 与共享样式 |

### 手势不变量（改 UI 前必读）

1. **同一时刻只能有一个手势仲裁者**。不要在新对象上另挂
   `PRESSED/PRESSING/RELEASED` 处理滑动；需要新手势能力时扩展 `ui_gesture`。
2. 挂载对象必须加 `LV_OBJ_FLAG_PRESS_LOCK`（`ui_gesture` 内部已做）。
3. 横向翻页跟手位置必须夹在 `[(page-1)*w, (page+1)*w]`；松手目标只能是
   `start_page ± 1`，**不允许用当前位置反算页号**（会跳页）。
4. 任何位移 > 10px 都置 `ui_gesture_did_drag()`；可点击回调必须先判
   `if (ui_gesture_did_drag()) return;`，否则拖动抽屉会误触。
5. 返回统一为**屏幕左边缘（x ≤ 24px）向右滑**；**不要添加左上角返回按钮**。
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

## 内存规则

- PSRAM：LVGL 对象溢出、音频 PCM 环形、解码任务栈（64KB）、扫描缓冲、封面。
- 内部 RAM：DMA 缓冲、I2S DMA、LVGL 绘制缓冲、实时任务栈。
- 大列表必须用 `ui_vlist`，不要为每条数据创建一个 `lv_obj`。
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

## 提交前自检

- [ ] `idf.py build` 无 error；app 镜像 < 4MB。
- [ ] 启动日志无 `Guru`/`assert`/`task_wdt`/`Out of memory`。
- [ ] 左右快速甩页每次只走一页；首尾页不越界。
- [ ] 左边缘右滑能返回；页面没有返回按钮。
- [ ] 拖动抽屉/列表后松手不会误打开 App。
- [ ] 内部 RAM > 80KB（WiFi/BT 关闭时），`dma largest` > 16KB。
- [ ] 新增中文文案无方框（缺字会回退 16px 或空白）。
