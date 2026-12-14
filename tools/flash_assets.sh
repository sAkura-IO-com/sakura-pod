#!/usr/bin/env bash
# 把中日韩字体子集写进 assets 分区（idf.py flash 不会碰这个分区）。
# 用法：
#   ./tools/flash_assets.sh                 # 默认 /dev/ttyACM0
#   PORT=/dev/ttyUSB0 ./tools/flash_assets.sh
set -euo pipefail

cd "$(dirname "$0")/.."

PORT="${PORT:-/dev/ttyACM0}"
FONT="${FONT:-assets/fonts/novel-fonts.fpk}"
OFFSET="${OFFSET:-0x790000}"
IDF_ACTIVATE="${IDF_ACTIVATE:-/home/sakura/.espressif/tools/activate_idf_v6.1.sh}"

if [[ ! -f "$FONT" ]]; then
    echo "找不到字体：$FONT" >&2
    echo "先生成：python tools/make_font_subset.py \\" >&2
    echo "  --input assets/fonts/src/NotoSansCJKsc-Regular.otf --output assets/fonts/ui-cjk.otf --mode common" >&2
    exit 1
fi

echo "==> write $FONT ($(du -h "$FONT" | cut -f1)) -> $OFFSET on $PORT"

# activate 脚本用 $0 判断是否被 source，放到 bash -c 里并把 $0 设成 bash
bash -c 'set +u; source "$1" >/dev/null 2>&1; set -u; shift; exec "$@"' \
    bash "$IDF_ACTIVATE" \
    python -m esptool --chip esp32s31 -p "$PORT" -b 460800 \
    --before default-reset --after hard-reset \
    write-flash --flash-size 16MB "$OFFSET" "$FONT"

echo "==> done"
