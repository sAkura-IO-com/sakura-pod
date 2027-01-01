# 版权与第三方声明（THIRD_PARTY_NOTICES）

SakuraPod（以下简称“本项目”）以 MIT 许可发布的原创代码，版权归
sAkura-IO 所有，全文见根目录 `LICENSE`。

本项目的部分代码与文档改写自下列开源项目，相关版权归原作者所有；
按 MIT 要求，其版权声明与许可全文保留在本文件与 `LICENSES/` 目录中。

## 1. 本项目原创部分

下列内容为本项目原创，© 2026 sAkura-IO，MIT：

- `components/danmaku/`：全新自研的 TH08 弹幕引擎（ECL / ANM / 子弹 / 对话框）
- `main/core/apps/danmaku/`、`tools/sim/`：TH08 会话胶水与主机模拟器
- `tools/th08_*.py`、`tools/make_font_subset.py`、`tools/sim_regression.py` 等工具脚本
- `main/core/ui/`、`main/core/api/`、`main/core/apps/` 中新增的界面、应用
  （小说阅读、中文拼音输入、FIDO 通行密钥、应用列表、手势底座等）
- `docs/`、`AGENTS.md`、`README.md` 等文档
- 其余未在上述上游项目中出现的文件

## 2. 衍生自 NightPlayer_FakePodNano（音乐播放器固件）

- 上游仓库：<https://gitee.com/ZYFDroid/night-player-fake-pod-nano>
- 作者 / 版权：ZYFDroid，`Copyright (c) 2026 ZYFDroid`
- 上游许可：MIT + Unlicense 混合许可，逐文件声明见上游 `LICENSING.md` / `REUSE.toml`

本项目 `main/` 下的音乐播放器代码（UI 界面与交互、播放逻辑、音乐库/封面/歌单、
标签解析、播放列表存储、文档等 **MIT 部分**）由该上游仓库改写而来，继续按 MIT 分发，
版权声明保留在 `LICENSES/NightPlayer_FakePodNano-MIT.txt`。

源自上游 **Unlicense 部分**（底层硬件驱动与通用能力：PMU/电池/显示/触摸/RTC/按键、
音频处理框架与解码包装、深度工作任务、NVS 配置读写、LVGL 内存/PPA 加速等）
的代码已进入公有领域，许可全文见 `LICENSES/Unlicense.txt`，无署名义务，
本项目在此致谢。

本项目对其所做的修改（2026，sAkura-IO）：目录重组、UI 框架与页面重写、
新增应用与功能（小说、拼音输入法、FIDO、TH08 等）、剔除未使用的上游模块。

## 3. 衍生自 eagler-touhou（TH08 引擎参考实现）

- 上游仓库：<https://github.com/YomotsuHisami/eagler-touhou>
- 上游提交：`359b897b56455250fc42a37093256ed47ba998b4`（2026-12-13），
  目录 `ports/th08/` 与 `common/`
- 作者 / 版权：`Copyright (c) 2026 YomotsuHisami`
- 许可：共享运行库与 TH08 移植源码为 MIT，全文见 `LICENSES/eagler-touhou-MIT.txt`；
  其中 thprac 相关部分 `Copyright (c) 2022 Ack`，同 MIT（见
  `archive/legacy-th08/component/upstream/web/cpp/game/THPRAC-LICENSE.txt`）

- `archive/legacy-th08/component/upstream/` 为上游源码快照（**仅存档、不参与构建**），
  来源说明见 `archive/legacy-th08/component/PROVENANCE.md`。
- `components/danmaku/`（自研弹幕引擎）、`main/core/apps/danmaku/` 与 `tools/sim/`
  为按行为重写的独立实现，上游源码仅作为 ECL / ANM 语义与对拍参照，
  其中 ANM 执行器语义参照自 `AnmExecutor.cpp`。

上游快照内附带的第三方代码（各自保留原许可）：

| 路径（archive 内） | 组件 | 许可 / 版权 |
| --- | --- | --- |
| `upstream/web/cpp/third_party/softfloat.c` | SoftFloat 3e | Berkeley（© The Regents of the University of California） |
| `upstream/web/cpp/game/THPRAC-LICENSE.txt` | thprac | MIT（© 2022 Ack） |
| `third_party/stb_image.h` | stb_image | public domain / MIT（© Sean Barrett） |
| `third_party/stb_truetype.h` | stb_truetype | public domain / MIT（© Sean Barrett） |
| `upstream/portable/sdl/third_party/miniaudio.h` | miniaudio | public domain / MIT（© David Reid） |
| `third_party/puff/` | puff（inflate） | zlib（© 2002-2013 Mark Adler） |

## 4. 衍生自 xkk6663/uext_screen（USB 扩展屏）

- 上游仓库：<https://github.com/xkk6663/uext_screen>
- 许可：Apache-2.0，全文见 `LICENSES/uext_screen-Apache-2.0.txt`
- `main/core/hardware/uext/` 与 `main/core/ui/apps/app_screen.c` 的副屏（USB 扩展屏）
  实现移植自该仓库（基于 Espressif `usb_extend_screen` 示例），并适配了本机的
  QSPI AMOLED、Pico Keys / FIDO 的 USB OTG 切换与 480→460 裁剪。

## 5. 東方 Project / 東方永夜抄 ～ Imperishable Night（TH08）

- 原作「東方永夜抄 ～ Imperishable Night」及其全部游戏素材（程序、图形、
  音乐、音效、文本、脚本数据等）的版权归 **ZUN（上海アリス幻樂団 /
  Team Shanghai Alice）** 所有。
- 本项目是**非官方、非商业的爱好者作品**，与 ZUN / 上海アリス幻樂団
  没有任何关联，也未获其授权或认可。
- **本仓库不包含任何原版游戏文件或由原版素材提取的数据**：
  `th08.dat`、`thbgm.dat` 以及由它们生成的
  `components/danmaku/assets/game_pack.bin` 均已列入 `.gitignore`，
  不随仓库或固件分发。`tools/th08_game_pack.py` 仅在本地从用户合法取得的
  `th08.dat` 中提取资源。
- 运行 TH08 需要玩家**自备从合法途径（如自购）取得的原版《东方永夜抄》数据文件**，
  对这些数据的使用受原作者条款约束。
- 仓库内的 TH08 运行时代码（`components/danmaku/`、`main/core/apps/danmaku/`、
  `tools/sim/` 等）是为嵌入式设备重新实现的代码，不包含原版游戏代码，许可为 MIT；
  其语义参考来自第 3 节所述 MIT 许可的上游项目。

## 6. 仓库内第三方组件

| 路径 | 组件 | 许可 / 版权 |
| --- | --- | --- |
| `components/libogg/` | libogg | BSD-3-Clause（© 2002 Xiph.Org Foundation，见 `COPYING`） |
| `components/tremor/` | Tremor（Vorbis 解码） | BSD-3-Clause（© 2002 Xiph.Org Foundation，见 `COPYING`） |
| `components/libhelix-aac/` | Helix AAC 解码器 | RealNetworks Public Source License 1.0（见 `LICENSE.RPSL`） |
| `components/esp_lcd_qspi_amoled/` | AMOLED 面板驱动 | Apache-2.0（© Espressif Systems，见 `license.txt`） |
| `components/esp_lcd_touch/` | 触摸组件 | Apache-2.0（© Espressif Systems，见 `license.txt`） |
| `components/esp_lcd_touch_cst820/` | CST820 触摸驱动 | Apache-2.0（© 2015-2023 Espressif Systems） |
| `main/core/audio_decoders/dr_flac.h` | dr_flac | public domain / MIT（© David Reid） |
| `main/core/audio_decoders/minimp3*.h` | minimp3 | CC0 / public domain（© Martin Fiedler） |

## 7. 外部依赖（不随本仓库分发，构建时获取）

- ESP-IDF 6.1（Apache-2.0）
- LVGL 9.5（MIT）、`espressif/esp_lvgl_port`（Apache-2.0）、
  `espressif/esp_jpeg`（Apache-2.0）、`espressif/esp-dsp`（Apache-2.0）、
  `espressif/cjson`（MIT）
- `pico-fido-idf-6.1`（<https://github.com/sAkura-IO-com/pico-fido-idf-6.1>）：
  **AGPL-3.0**。作为独立组件在构建时拉取；分发包含它的固件二进制时，
  须同时履行 AGPL-3.0 的源码提供义务。
- `lvgl_pinyin_ime`（<https://github.com/sAkura-IO-com/lvgl_pinyin_ime>）：
  Apache-2.0（上游 fork 自 `VanillaNahida/lvgl_pinyin_ime`）

## 8. 字体与数据

- `assets/fonts/ui-cjk.otf`、`assets/fonts/novel-fonts.fpk` 与
  `main/core/ui/fonts/`、`main/core/ui/fonts/ui_font_content_*.c`
  中的烘焙位图字体均派生自 Noto Sans CJK SC 子集：
  © 2014-2021 Adobe，SIL Open Font License 1.1，全文见
  `assets/fonts/LICENSE-NotoSansCJK.txt`。
- `main/core/text/translit_han_data.c` 由 pypinyin（MIT）与
  Unicode Unihan（Unicode License）数据生成。
