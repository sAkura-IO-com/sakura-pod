#!/usr/bin/env bash
# 生成音乐列表专用的 24px/2bpp 烘焙字体。
#
# 字符集 = 当前曲库实际用到的字符（assets/fonts/playlist_charset.txt，
#          由 CONFIG_POD_FONT_CHARSET_DUMP 从 pldata 播放列表导出）
#        + UI/API 源码里的所有中文字符串（保证音乐页面的固定文案也覆盖）。
#
# 为什么不全量烘焙 CJK：2 万汉字 × 3 字号会超过 4MB app 分区；
# 这里只烘焙真实用到的约 2000 字，生僻字由 TinyTTF fallback 兜底。
set -euo pipefail

cd "$(dirname "$0")/.."

FONT="${FONT:-assets/fonts/src/NotoSansCJKsc-Regular.otf}"
OUT24="main/core/ui/fonts/ui_font_content_24.c"
OUT20="main/core/ui/fonts/ui_font_content_20.c"
CHARSET_FILE="assets/fonts/playlist_charset.txt"

if [[ ! -f "$FONT" ]]; then
    echo "找不到字体：$FONT" >&2
    exit 1
fi
if [[ ! -f "$CHARSET_FILE" ]]; then
    echo "找不到曲库字符集：$CHARSET_FILE" >&2
    echo "请开启 CONFIG_POD_FONT_CHARSET_DUMP，从串口抓取 CHARSET 行后保存" >&2
    exit 1
fi

SYMS="$(python3 - "$CHARSET_FILE" <<'PY'
import glob, re, sys
chars = set(open(sys.argv[1], encoding='utf-8').read())
files = glob.glob('main/core/ui/**/*.c', recursive=True) + glob.glob('main/core/api/*.c')
for f in files:
    if '/fonts/' in f:
        continue
    text = open(f, encoding='utf-8', errors='ignore').read()
    for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', text):
        for ch in m.group(1):
            if ord(ch) > 0x7f:
                chars.add(ch)
print(''.join(sorted(chars)))
PY
)"

npx --yes lv_font_conv \
    --font "$FONT" --size 24 --bpp 2 --no-compress --no-kerning \
    --range 0x20-0x7E --symbols "$SYMS" \
    --format lvgl --lv-include lvgl.h \
    --lv-font-name font_ui_content_24 \
    --lv-fallback lv_font_montserrat_24 \
    -o "$OUT24"

npx --yes lv_font_conv \
    --font "$FONT" --size 20 --bpp 2 --no-compress --no-kerning \
    --range 0x20-0x7E --symbols "$SYMS" \
    --format lvgl --lv-include lvgl.h \
    --lv-font-name font_ui_content_20 \
    --lv-fallback lv_font_montserrat_20 \
    -o "$OUT20"

echo "生成完成：$OUT24 $OUT20"
ls -lh "$OUT24" "$OUT20"
