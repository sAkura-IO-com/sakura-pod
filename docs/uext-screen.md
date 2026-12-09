# 副屏 App（USB 扩展屏）

把整块 460×460 AMOLED 借给 Windows 当一块 **480×480 USB 扩展屏**。视频流
完全绕过 LVGL（不建对象、不做合成），由硬件 JPEG 解码后直接写面板帧存；
运行期间暂停音乐、关闭自动息屏，按 **上键** 退出并恢复一切。

代码移植自 [xkk6663/uext_screen](https://github.com/xkk6663/uext_screen)
（Espressif `usb_extend_screen` 示例），适配了本机的 QSPI AMOLED、与
Pico Keys/FIDO 共用 USB OTG 的切换，以及 480→460 的裁剪。

## 使用

1. USB-C **翻面**插入电脑（走 OTG 方向，和 USB 声卡/读卡器同一面）。
2. 主界面 → 应用列表 → **副屏** → 「启动副屏」。
3. Windows 会多出一块显示器：`设置 → 系统 → 显示` 选「扩展这些显示器」，
   缩放建议 100%。驱动用 xfz1986 的已签名 IDD 驱动（VID 303A / PID 2987）。

> **如果副屏全黑 / 日志里一直刷 `drop jpeg 800x480`**：说明驱动读到了
> 服务级的注册表覆盖值（以前给别的项目设过 800×480）。固件只支持
> 480×480，删掉这个覆盖值即可（管理员 CMD，插拔一次 USB 后生效）：
>
> ```bat
> reg delete "HKLM\SYSTEM\CurrentControlSet\Services\xfz1986_usb_graphic\Parameters" /v udisp /f
> ```
>
> 之后驱动会改用本机的 `R480x480_...` Product 字符串。

### 主机分辨率必须是 480×480
4. 运行中按 **上键** 退出；LVGL、自动息屏、睡眠定时、FIDO 都会恢复。
   （退出时 Windows 会重新枚举一次 USB 设备。）

## 关键实现

| 文件 | 职责 |
|---|---|
| `core/hardware/uext/uext_screen.c` | 会话状态与「收帧 → 解码 → 刷屏」主循环 |
| `core/hardware/uext/uext_usb.c` | 设备描述符、Vendor 收帧、FIDO USB 栈切换 |
| `core/hardware/uext/uext_frame.c` | 4×128KB PSRAM 帧池（空/满双队列） |
| `core/hardware/uext/uext_lcd.c` | 硬件 JPEG 解码、字节序交换、居中裁剪 |
| `core/ui/apps/app_screen.c` | 页面与会话任务（挂起/恢复 LVGL、暂停音乐、睡眠定时） |
| `core/hardware/display.c` | `display_draw_frame_raw()` 整帧直写 + DMA 完成等待 |

### 主机分辨率必须是 480×480

驱动选择分辨率的优先级是 **注册表覆盖值 > 设备 Product 字符串**，而且只
认它内置的那张固定模式表（460×460 不在表里）。固件只接受 **480×480**
的 JPEG：其它尺寸直接丢弃并打印一次日志，不做缩放（省 PSRAM、省带宽）。
如果日志一直出现 `drop jpeg 800x480`，删掉上面的注册表 `udisp` 覆盖值。

### 为什么报告 480×480 而不是 460×460

Windows 端 xfz1986 驱动只支持一张固定的模式表（240×240 / 320×240 /
480×480 / 640×480 / 800×480 / 1024×600 …），**460×460 不在表里**，而
分辨率来自设备 Product 字符串（`R480x480_Ejpg6_Fps30_Bl128`）。

面板驱动 IC 的 GRAM 是 480×480，可见区是 `x=10..469, y=0..459`
（`X_GAP=10`）。所以：

- 设备上报 480×480，主机按 480×480 渲染；
- 整幅 480 宽画面写到 GRAM `x=0..479`（`draw_bitmap(x_start=-10)`），
  可见区自然取中间 460 列；
- 源图纵向偏移 10 行（`y=10..469` 写进 GRAM `y=0..459`）→ 等效于
  桌面**居中裁掉 460×460**，左右各损失 10 列、上下各 10 行；
- `480×460×2 = 441600 B` 是 64 的整数倍，配合 `psram_dma_direct`，
  SPI DMA 直接读 PSRAM，**不会**在内部 RAM 里分配 441KB 的 bounce 缓冲。

### 与 FIDO 共用 USB

本机只有一套 USB OTG，Pico Keys/FIDO 开机就占用了它。进入副屏时：

1. 把 pico 的 `tinyusb_config_t` 复制保存，`tinyusb_driver_uninstall()`；
2. 用本模块的描述符 `tinyusb_driver_install()`；
3. 退出时卸掉我们的，再把保存的 pico 配置装回去（Windows 重新枚举 FIDO）。

`tud_vendor_rx_cb / tx_cb / control_xfer_cb` 在 pico-keys-sdk 里已有强符号，
`main/CMakeLists.txt` 给该组件加了编译宏把它们改名成 `picokeys_*`；TinyUSB
的调用落到 `uext_usb.c` 里的同名强符号上：副屏模式收帧，其余状态转发回
pico。两套设备不会同时存在，也不会互相踩回调。

> 这也是 ESP32-S31 上 TinyUSB 的 `TUD_OPT_HIGH_SPEED` 恒为 1 的原因：设备
> 实际跑 **High Speed**，描述符必须同时提供 FS / HS configuration + device
> qualifier（本模块已提供）。

### 性能与调参

Product 字符串里的参数：

| 字段 | 当前 | 说明 |
|---|---|---|
| `R480x480` | 固定 | 驱动模式表里唯一合适的方形模式 |
| `Ejpg6` | 6 | JPEG 质量 1~10；调高更清晰、带宽/CPU 更高 |
| `Fps30` | 30 | 主机侧帧率上限；面板 40MHz QSPI 上限约 40fps |
| `Bl128` | 128KB | 单帧上限，超限主机自动降质量 |

单帧流水线：USB 收帧（HS）→ JPEG 硬解 ~12ms → 交换字节序 ~2ms →
QSPI 整帧 441KB ~18ms（40MHz）→ 约 25~30fps。解码和刷屏在 Core1，
TinyUSB 任务在 Core0，互不阻塞；WiFi 开着也不影响音频（音频同样在 Core1）。

### 内存

- 解码缓冲 480×480×2 = 450KB（PSRAM，64B 对齐）
- 帧池 4×128KB = 512KB（PSRAM）
- 页面/会话任务不占内部大块内存

## 已知限制

- 只做**视频**：不带触摸 HID、不带 UAC，避免和本机触摸/音频抢占资源。
- 只支持 480×480 主机画面，显示桌面的中间 460×460（四边各裁 10px）。
- 驱动注册表里若有旧的 `udisp` 覆盖值会改用别的分辨率，设备端会直接丢帧；
  删掉该值即可（见上文）。
- 进入/退出各触发一次 USB 重新枚举，Windows 需要 1~2 秒重新识别；
  退出后 FIDO 密钥设备也会重新出现在设备管理器里。
