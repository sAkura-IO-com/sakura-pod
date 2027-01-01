# SakuraPod

ESP32-S31 多功能随身播放器固件（ESP-IDF 6.1）：音乐播放器 + FIDO 通行密钥 +
小说阅读 + USB 扩展屏 + TH08 弹幕游戏，面向 FakePodNano Pro（S31 版）硬件：
ESP32-S31（320MHz 双核）+ 460×460 CO5300 AMOLED + CS43131 耳放 + AXP2101 PMU +
PCF85063A RTC + CST820 触屏 + TF 卡。

> 感谢 [NightPlayer_FakePodNano](https://gitee.com/ZYFDroid/night-player-fake-pod-nano)
> 开源的音乐播放器固件，本项目的播放器部分基于它改写而来。
> 同样感谢 [eagler-touhou](https://github.com/YomotsuHisami/eagler-touhou)
> 的 TH08 移植实现与 [xkk6663/uext_screen](https://github.com/xkk6663/uext_screen) 的副屏方案。

## 功能

### 音乐播放器（系统首页）
- **本地曲库**：扫描 TF 卡，2000 首全量扫描约 3~5 秒；文件夹页 / 歌曲页 /
  正在播放首页 / 播放设置页四页横向翻页
- **格式**：MP3（minimp3）、FLAC（dr_flac）、AAC/M4A（Helix + 自研 ADTS/MP4 解复用）、
  WAV、OGG Vorbis（Tremor）
- **标签与封面**：MP3 ID3v1/v2、FLAC / OGG Vorbis Comment 读取标题与歌手；
  内嵌封面（ID3 APIC / FLAC PICTURE / OGG）与目录封面（cover.jpg 等，仅 JPEG）
- **排序索引**：按首字母 A–Z / # 分组，内置中/英/日/韩读音转换表（拼音、假名、
  韩文罗马字、Unihan 汉字读音）；右侧索引栏快速跳转、右下画圈按钮快速翻页
- **播放控制**：播放 / 暂停、上一曲 / 下一曲、进度拖动、三种循环模式、随机播放，
  记住上次播放位置与每文件夹滚动位置
- **音效**：EQ 均衡器（预设 + 自定义调音）、音量控制、动态封面背景

### 控制中心 / 应用列表
- 首页下拉打开控制中心：WiFi 状态、亮度 / 音量实时滑块、快捷磁贴
- 首页上滑打开应用列表（图标网格 / 列表两种布局），可进入设置、关于、
  小说、WiFi、副屏、密钥、文件（占位）、TH08

### 小说阅读器
- 接入 Legado 书源（`legado-js-web` 兼容的 HTTP 书源）：搜索、书架、详情、
  换源、目录、章节阅读
- 中文拼音输入法搜索（`lvgl_pinyin_ime`）
- 章节缓存到 TF 卡，离线可读；点击翻页 / 瀑布流两种阅读模式，上下章预加载

### 密钥（Pico Keys / FIDO）
- 嵌入式 Pico Keys / FIDO 通行密钥栈（USB HID/CCID），任何页面弹出用户确认（UP）
  提示，息屏时自动唤醒
- 「密钥」应用页：栈状态与指示灯语义显示、一键原地重启密钥栈

### 副屏（USB 扩展屏）
- 通过 USB-C 把 460×460 AMOLED 借给 Windows 当 480×480 扩展屏；硬件 JPEG 解码
  绕过 LVGL 直接刷屏，运行中按上键退出

### TH08 弹幕游戏
- 全新自研 60Hz 弹幕引擎（`components/danmaku/`），460×460 软件渲染，
  提供主机模拟器 `tools/sim/` 用于离线验证
- 按原版语义实现 ECL 字节码 / 时间轴 / 对话脚本、子弹 extras、原生回调、
  Boss 生命周期与符卡、ANM 动画、原版 BGM / 音效
- 可玩内容：主线 1~8 面（含 4A/4B、6A/6B、EX Extra 妹红）、Spell Practice、
  Last Word（6 张单卡）、HISTORY 记录页、分数/符卡/解锁存档、结局与 Staff Roll
- **需要自备原版《东方永夜抄》数据**：`th08.dat` 生成本地资源包（不入库），
  `thbgm.dat` 放 TF 卡；详见 [`docs/th08.md`](docs/th08.md)

### WiFi 与网络
- WiFi 总开关、扫描并连接附近网络、已连接 / 已保存列表
- 网络日志（UDP 推送到局域网主机，可在设置中开关）
- 可为小说书源提供联网能力

### 系统与电源
- 设置页：电池状态、显示亮度、应用列表布局、自动息屏、睡眠定时、
  盲操模式、电池保护（4.1V / 4.2V 充电上限）、网络日志
- 睡眠定时：到点暂停并息屏，最后 30 秒音量渐降
- 实体按键：亮屏调音量 / 长按关机 / 双键息屏；息屏下上=播放暂停、下=下一曲、
  下长按=上一曲；息屏后独立触摸盲操（双击播放、左右切歌、上下调音量）
- 低功耗调频：亮屏 320MHz、息屏 80/160MHz

### 开发与测试工具
- `tools/sim/dm_sim`：TH08 主机模拟器（支持自动游玩、录像帧导出、截图、
  存档注入、卡带切换）
- `tools/sim_regression.py`：TH08 全量回归脚本（4 难度 × 12 角色、9 条路线通关、
  练习 / 菜单 / 存档 / 资源包切换）
- `tools/th08_*.py`：TH08 资源解包 / ECL 编译 / 轻量资源包生成
- `tools/gen_ui_fonts.sh`、`make_font_subset.py`、`gen_novel_fonts.sh`：字体烘焙
- `tools/test_*.py`、`tools/bootlog.py`、`tools/mem_report.py`：音频 / 标签 / 封面测试与串口日志工具

## 依赖仓库

本项目由三个仓库组成，**必须三者同级放置**（缺省布局，可用环境变量覆盖）：

| 仓库 | 作用 |
|---|---|
| `sakura-pod` | 主固件（本仓库） |
| `pico-fido` | Pico Keys / FIDO 栈（作为组件嵌入） |
| `lvgl_pinyin_ime` | LVGL 中文拼音输入法组件（使用带 `set_key_width()` 的 fork） |

```bash
git clone https://github.com/sAkura-IO-com/pico-fido-idf-6.1.git   pico-fido
git clone https://github.com/sAkura-IO-com/sakura-pod.git          sakura-pod
git clone https://github.com/sAkura-IO-com/lvgl_pinyin_ime.git     lvgl_pinyin_ime
# 三者放在同一个父目录下：
#   <parent>/sakura-pod
#   <parent>/pico-fido
#   <parent>/lvgl_pinyin_ime
```

> 注意：`lvgl_pinyin_ime` 请用 `sAkura-IO-com/lvgl_pinyin_ime` 这个 fork，
> 它包含 `app_novel` 需要的 `lv_pinyin_ime_set_key_width()` 以及 IDF 6.x 下
> 必需的 `fatfs` 依赖声明；上游 `VanillaNahida/lvgl_pinyin_ime` 不含这些改动。

依赖放在别处时，用环境变量覆盖：

```bash
export PICO_FIDO_DIR=/path/to/pico-fido
export LVGL_PINYIN_IME_DIR=/path/to/lvgl_pinyin_ime
```

`pico-fido/pico-keys-sdk` 是子模块，`pico-fido` 里的 `third-party/`
（mbedtls / tinycbor 等）会在配置阶段由 `cmake/deps.cmake` 自动拉到固定版本，
**无需手动准备，也不应提交**。

## 构建

```bash
source <esp-idf>/export.sh          # ESP-IDF v6.1（目标 esp32s31）
cd sakura-pod
idf.py reconfigure                   # 首次会拉取第三方依赖
idf.py build
idf.py -p /dev/ttyACM0 flash monitor # 串口 115200
```

首次构建无需任何本机绝对路径配置：依赖默认按同级目录解析。

## 说明

- 不要手改 `sdkconfig`；配置写在 `sdkconfig.defaults`，改后
  `rm -f sdkconfig sdkconfig.old && idf.py reconfigure`。
- 新增中文 UI 文案后必须重跑 `bash tools/gen_ui_fonts.sh`，否则缺字显示方框。
- 其它开发约定见 `AGENTS.md`。

## 许可证与版权

- 本项目原创代码以 **MIT** 许可发布，见 [`LICENSE`](LICENSE)（© 2026 sAkura-IO）。
  播放器固件部分改写自
  [NightPlayer_FakePodNano](https://gitee.com/ZYFDroid/night-player-fake-pod-nano)
  （© 2026 ZYFDroid，MIT + Unlicense）；TH08 引擎语义参考
  [eagler-touhou](https://github.com/YomotsuHisami/eagler-touhou)
  （© 2026 YomotsuHisami，MIT）。
- 完整的第三方组件、字体与上游声明见
  [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)，许可全文在 `LICENSES/`。
- **东方永夜抄（TH08）**：原版游戏及其素材版权归 ZUN / 上海アリス幻樂団所有，
  本项目为非官方爱好者作品，与原作者无关；仓库**不包含**任何原版游戏数据
  （`th08.dat` / `thbgm.dat` / `game_pack.bin` 均不入库），运行需自备合法取得的原版文件。
- 外部组件 `pico-fido` 为 **AGPL-3.0**（见 `THIRD_PARTY_NOTICES.md` 第 7 节）；
  分发含该组件的固件镜像时须同时提供其完整源码。

## 版权声明

```
SakuraPod — 原创部分 Copyright (c) 2026 sAkura-IO (MIT)
基于 NightPlayer_FakePodNano Copyright (c) 2026 ZYFDroid (MIT + Unlicense)
TH08 引擎语义参考 eagler-touhou Copyright (c) 2026 YomotsuHisami (MIT)
东方 Project / 東方永夜抄 © ZUN / Team Shanghai Alice
```

