#!/usr/bin/env bash
# 生成系统 UI 的 2bpp 位图字体（lv_font_conv）。
# 输入：Noto Sans CJK SC（OFL），见 assets/fonts/src/ 与 LICENSE。
# 输出：main/core/ui/fonts/ui_font_{20,24,32,display}.c
#
# 字符集从 UI/API 源码的字符串字面量自动提取（跳过生成的字体数据目录），
# 新增文案后直接重跑本脚本即可，不需要手工维护 SYMS。
set -euo pipefail

cd "$(dirname "$0")/.."

FONT="${FONT:-assets/fonts/src/NotoSansCJKsc-Regular.otf}"
OUT="main/core/ui/fonts"

SYMS="$(python3 - <<'PY'
import glob, re
base = ("设置关于小说音乐密钥文件控制中心勿扰省电亮度音量步心率卡路里站立活动"
        "天气晴今日快捷卡片未在播放左右滑动切换首页樱花舱正在校时年月日周一二三四五六"
        "显示与自动无线连接本机二选一°×·中日韩语小时项")
chars = set(base)
files = (glob.glob('main/core/ui/**/*.c', recursive=True) + glob.glob('main/core/api/*.c')
         + ['main/core/utils/fake_shutdown.c', 'main/core/hardware/audio/eq.c'])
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

if [[ ! -f "$FONT" ]]; then
    echo "找不到字体：$FONT" >&2
    exit 1
fi

mkdir -p "$OUT"

for s in 20 24 32; do
    npx --yes lv_font_conv \
        --font "$FONT" --size "$s" --bpp 2 --no-compress --no-kerning \
        --range 0x20-0x7E --symbols "$SYMS" \
        --format lvgl --lv-include lvgl.h \
        --lv-font-name "font_ui_$s" \
        --lv-fallback "lv_font_montserrat_$s" \
        -o "$OUT/ui_font_$s.c"
done

# 表盘时间：只含数字和冒号；160px 在 460 宽屏上约 400px 宽
npx --yes lv_font_conv \
    --font "$FONT" --size 160 --bpp 2 --no-compress --no-kerning \
    --range 0x30-0x3A \
    --format lvgl --lv-include lvgl.h \
    --lv-font-name font_ui_display --lv-fallback lv_font_montserrat_24 \
    -o "$OUT/ui_font_display.c"

echo "生成完成：$OUT"
ls -lh "$OUT"
