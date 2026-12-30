# TH08 新引擎交接说明

> 给下一台电脑 / 下一个接手人的操作手册。详细规划见
> `docs/th08-full-port-plan.md`，详细缺口见 `docs/th08-gaps.md`，
> 功能说明见 `docs/th08.md`。

## 1. 分支与代码状态

- **工作分支**：`backup/main-20261215`（已推送到 `origin`）。
  `main` 分支**不含**这套 TH08 代码，不要切错。
- 关键提交：
  - `42a31e8` 全新自研弹幕引擎替换旧移植（音频/资源包/模拟器/旧引擎归档）
  - `9aeaf8a` ECL 原版 Stage 1 运行时 + 设置页与完整 UI
  - `5c7864e` 标题/设置页性能优化（23 → 61 FPS）
  - `ca353e5` NVS 读写改走 `deep_worker`（修 PSRAM 栈写 flash 断言）
  - `c5af2c1` 接入原版 Stage 2（多关卡背景/Boss/曲目切换）
  - `2dbdfd3` 自动测试日志/缩略图仅在演示模式触发
  - `8199125` 交接文档（含会话记录与缺口清单）
- 架构：
  - `components/danmaku/`：纯引擎（渲染 / 固定 60Hz 逻辑 / ECL 运行时）
  - `main/core/apps/danmaku/dm_session.cpp`：面板接管、双缓冲、帧调度、设置/存档、按键
  - `main/core/apps/danmaku/dm_audio.cpp`：BGM 流 + 音效混音
  - `archive/legacy-th08/`：旧移植参考，**不参与构建**（语义/对拍参考用）
  - `tools/th08_game_pack.py`：从 `th08.dat` 生成本地资源包
  - `tools/th08_ecl.py`：ECL 解析/反汇编/编译
  - `tools/sim/`：主机模拟器，可直接出全屏 PPM 截图，不用烧录

## 2. 环境与依赖

- ESP-IDF **v6.1**（本机在 `/home/sakura/.espressif`，激活脚本
  `/home/sakura/.espressif/tools/activate_idf_v6.1.sh`）。
- 两个外部兄弟仓库（顶层 `CMakeLists.txt` 需要，默认找仓库同级目录）：
  - `<parent>/pico-fido`（或设 `PICO_FIDO_DIR`）
  - `<parent>/lvgl_pinyin_ime`（或设 `LVGL_PINYIN_IME_DIR`）
- Python 3 + Pillow（生成资源包时用，`tools/th08_game_pack.py` 依赖 PIL）。
- 串口：`/dev/ttyACM0`，115200；设备 ESP32-S31，460×460 QSPI AMOLED，
  16MB flash / 16MB PSRAM。

## 3. 本地必须准备、但不在 git 里的文件

| 文件 | 目标位置 | 说明 |
|---|---|---|
| `game_pack.bin` (2.3MB) | `components/danmaku/assets/game_pack.bin` | Stage1/2 资源包，CMake 检测到则嵌入固件；被 `.gitignore` 忽略 |
| `th08.dat` (46MB) | 仓库根目录（或任意，生成 pack 时指定路径） | 原版数据；生成 pack 用，设备运行不需要 |
| `thbgm.dat` (450MB) | 仓库根目录（或 SD） | 设备播 BGM 用；放到 SD `/sdcard/thbgm.dat` 或 `/sdcard/th08/thbgm.dat` |
| `sdkconfig` | 仓库根目录（可选） | 由 `sdkconfig.defaults` 自动生成，可直接删掉重新 `reconfigure` |

- 这三个数据文件已在本机打包为
  `/home/sakura/th08-data-bundle.tar.gz`（456MB，含 README 与 SHA-256），
  拷到新机器后：
  ```bash
  tar -xzf th08-data-bundle.tar.gz --strip-components=1 -C ~/sakura-pod
  ```
- 如果没有拷 `game_pack.bin`，可以重新生成：
  ```bash
  python tools/th08_game_pack.py th08.dat \
    --out components/danmaku/assets/game_pack.bin
  ```
- 运行时可用 SD 覆盖资源包：`/sdcard/th08/game_pack.bin` 优先于内置包。
- 校验和：
  ```
  3b8ed896a0607d64d7b1b86e5d655c2a28179cc8be6be2db5998425c7d864832  th08.dat
  2c2ef05f9ff6f43f752dae5da519a2477372c3f8875b7b44996a8f69fdad4d89  thbgm.dat
  18bee9b923411df0bc005d31d144ab5fdb1cdfa5f605d33ef3f42f7c7b3f0cce  game_pack.bin
  ```

## 4. 构建与烧录

```bash
cd ~/sakura-pod
source /home/sakura/.espressif/tools/activate_idf_v6.1.sh
idf.py build
idf.py -p /dev/ttyACM0 flash          # 只烧 app（字体/assets 分区不动）
```
- 首次换新板/新分区：`PORT=/dev/ttyACM0 tools/flash_assets.sh`（字体分区）。
- 当前 `sdkconfig.defaults` 里有 `CONFIG_TH08_AUTOSTART=y`：开机 12 秒后
  自动进入 TH08 标题页（`EXIT` 回系统 UI）。正式用可删掉该行并重新生成
  `sdkconfig`：`rm -f sdkconfig sdkconfig.old && idf.py reconfigure && idf.py build`。
- 资源包未嵌入时也能编译，但游戏会提示缺资源包。

## 5. 操作与功能现状

- 触控：任意位置拖动移动；右下 `SLOW` 切换低速；左下 `BOMB`；右上角暂停。
- 硬件键（游戏独占屏幕时）：上键短按暂停/继续，下键短按炸弹，上键长按退出。
- 标题页：`SAKURA STAGE`（自研关卡）/ `ORIGINAL STAGE 1` / `ORIGINAL STAGE 2` /
  `SETTINGS` / `EXIT`。
- 设置页（`SETTINGS`）：难度 EASY/NORMAL/HARD/LUNATIC、BGM 音量、SFX 音量、
  触控速度 60–160%、显示 FPS；写 NVS：`dm_diff/dm_bgm/dm_sfx/dm_touch/dm_fps`。
- 暂停页：RESUME / SETTINGS / QUIT；GameOver 原地重试；Clear 回标题。
- 最高分：NVS `dm_hi`，暂停/结束/退出落盘。
- 当前已跑通：原版 Stage 1、Stage 2（四难度掩码）、BGM 曲目切换
  （标题 `th08_01` / Stage1 `th08_00` / Stage2 `th08_04`）+ 9 个音效。
- 性能实测（460×460）：标题 61 FPS（12ms）；原版 Stage1 39–61 FPS；
  Stage2 49–60 FPS；Normal 100–150 弹 60 FPS。

## 6. 调试与自动化测试

- 串口抓日志：
  ```bash
  python tools/bootlog.py --port /dev/ttyACM0 --seconds 30 --out logs/boot.log --no-echo
  ```
- 每秒日志：`danmaku: fps=.. render=..us wait=..us steps=.. ...`；
  ECL 关附带 `tl=pc/总数 t=.. | #0 sub=.. ...`。
- 临时无人值守跑关卡：在 `main/core/apps/danmaku/dm_session.cpp` 的
  `#if CONFIG_TH08_AUTOSTART` 块内加：
  ```cpp
  dm::game_set_autoplay(true);
  dm::game_start_stage(1);   // 1=Stage1, 2=Stage2
  ```
  重新编译烧录；autoplay 时还会在帧 200/1400/2600 导出 `DM_THUMB` 缩略图、
  记录触摸事件。测试完记得改回原样（只显示标题）。
- 主机模拟器（改代码/画面优先用，不用烧录）：
  ```bash
  make -C tools/sim
  tools/sim/dm_sim components/danmaku/assets/game_pack.bin \
    --stage 1 --frames 3600 --shots 300,900,1800,3000 --prefix /tmp/dm
  # 可选：--ecl --stage 1|2 --diff 0..3 --autoplay --title
  #       --tap 帧,x,y  --drag 帧0,x0,y0,帧1,x1,y1  --hold 帧,x,y
  # 输出 /tmp/dm_XXXX.ppm（P6），可用 PIL 转 PNG 查看
  ```
- 烧录/重启前确认用户没在用设备。

## 7. 关键踩坑与约束（改动前必读）

1. **PSRAM 栈任务禁止直接 NVS/Flash 写入**：会触发
   `assert failed: spi_flash_disable_interrupts_caches_and_other_cpu` 重启。
   配置读写/最高分落盘统一走 `deep_worker_call(...)`（见 `dm_session.cpp`）。
2. **BGM 流缓冲必须放 PSRAM**：放内部 RAM 会挤掉 I2S DMA 的连续内存，
   报 `audio: wired start failed: ESP_ERR_NO_MEM`（DAC 不启动、无声）。
3. **大图/背景/Logo/HUD 条必须在启动时复制进 PSRAM**，不要每帧从 flash
   mmap 读（读 423KB 背景一项就 ~16ms）；标题/设置用预烘焙暗化背景，
   按钮用不透明填充（`gfx_fill_blend` 每像素 ~100ns，全屏 ≈22ms）。
4. 弹幕按 y 排序绘制以提升缓存命中；`gfx_fill_blend` 只用于暂停/结束遮罩。
5. 游戏任务固定在 **Core0**，音频任务在 **Core1**；渲染/逻辑解耦，逻辑固定
   60Hz，渲染掉帧不能让游戏变慢。
6. 内部 RAM 极紧（开局 ~70KB，I2S/LVGL/DMA 要留）：大缓存一律 PSRAM。
7. 自动测试日志/缩略图仅在 `autoplay` 时触发，避免正常游玩串口阻塞。
8. 退出/暂停/设置/存档/回标题路径已实测无重启；改完退出流程要回归。

## 8. ECL 运行时说明

- 离线编译：`python tools/th08_ecl.py compile th08.dat ecldata1.ecl out.bin`；
  包内 `ecl_stage1` / `ecl_stage2` 即编译结果（Header + 子程序表 + 44 字节
  指令记录 + 时间轴）。
- 运行时在 `components/danmaku/src/dm_ecl.cpp`，当前实现 Stage1/2 用到的
  opcode 子集（变量/算术/跳转/调用/等待/插值/移动原语/发射器 96–113/
  extra/生成 90–94/道具/符卡 122–123/生命周期/时间轴 op10/13/14 等）。
- 坐标：ECL 384×448 → 屏幕等比 460/448=1.0268，水平偏移约 33px；
  速度/位移乘比例，角度不变，瞄准公式不用换算。
- 已知未实现：95（清敌）、128（符卡背景特效）、激光 114–121、async 135、
  中断 88/89/125/126、原生回调 136/137、拖尾 157 等，详见 `docs/th08-gaps.md`。
  新增关卡前先跑 `python tools/th08_ecl.py hist th08.dat ecldataN.ecl` 看
  opcode 分布再补运行时。

## 9. 下一步工作入口

按 `docs/th08-full-port-plan.md` 执行，先做 P0 / Sprint 1：
1. 主机编译旧参考玩法层作为 oracle，导出逐帧 trace；
2. 补完精确数值层（Extended/Scalar/RNG/Timer）与单测；
3. 写 `tools/th08_full_pack.py`（全资源 → SD 优化包）与校验工具；
4. 把 ECL 运行时补全并接入全量关卡/系统（缺口见 `docs/th08-gaps.md`）。
待确认决策见 `docs/th08-full-port-plan.md` §16（屏幕布局 A/B、资源流程、
文本语言、Replay/存档兼容等）。
