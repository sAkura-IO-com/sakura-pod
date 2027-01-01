# TH08 源码来源

- 上游仓库：`eagler-touhou`（<https://github.com/YomotsuHisami/eagler-touhou>）
- 上游提交：`359b897b56455250fc42a37093256ed47ba998b4`（2026-12-13）
- 上游目录：`ports/th08/web/cpp/game`、`ports/th08/web/cpp/platform`、
  `ports/th08/portable/{sdl,input,numeric}`、`common/include/eagler`
- 许可证：游戏核心为 MIT；thprac 部分为 MIT（见
  `upstream/web/cpp/game/THPRAC-LICENSE.txt`）。`softfloat.c` 为 Berkeley
  许可；stb_image/stb_truetype 为 public domain/MIT。

本目录的 `upstream/` 是上游快照，ESP32 平台层位于 `esp32/`，与上游的差异
尽量集中在以下文件：

- `upstream/web/cpp/platform/BrowserRuntime.*`：ESP32 归档、文件、字体、
  16 位图片与内存路径。
- `upstream/web/cpp/game/`：少量 C++ 编译器兼容修正、懒分配敌人 ECL VM、
  固定池容量配置、ANM 原始数据压缩与流式加载。
- `esp32/`：软件光栅器、音频设备、SD 归档、PSRAM 分配器、stb 图片解码桥。

更新上游快照时，先对照 `git diff` 重新应用这些标记为 `TH_ESP32` 的补丁，
不要把 Web 前端、SDL3/GLES 宿主或 Emscripten 胶水复制进来。
