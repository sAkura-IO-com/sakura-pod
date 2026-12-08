# SakuraPod

ESP32-S31 音乐播放器 + FIDO 通行密钥固件（ESP-IDF 6.1）。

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
