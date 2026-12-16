#!/usr/bin/env bash
# 构建并打包完整固件（bootloader + 分区表 + app + assets 字体）到 build/sakura-pod-full.bin。
# 用法：
#   ./build_full_fw.sh              # 编译后合并
#   SKIP_BUILD=1 ./build_full_fw.sh # 复用现有 build 直接合并
#   OUT=xxx.bin ./build_full_fw.sh  # 指定输出路径
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
IDF_ACTIVATE="${IDF_ACTIVATE:-/home/sakura/.espressif/tools/activate_idf_v6.1.sh}"
FONT="${FONT:-assets/fonts/novel-fonts.fpk}"
OUT="${OUT:-build/sakura-pod-full.bin}"
SKIP_BUILD="${SKIP_BUILD:-0}"

# activate 脚本依据 $0 判断是否被 source，这里用 $0=bash 的 bash -c 包裹
bash -c '
set -euo pipefail
set +u
source "$1" >/dev/null 2>&1
set -u
cd "$2"
FONT="$3"
OUT="$4"
SKIP_BUILD="$5"

if [[ "$SKIP_BUILD" != "1" ]]; then
    idf.py build
fi

if [[ ! -f "$FONT" ]]; then
    echo "找不到字体资源：$FONT" >&2
    echo "请先生成：python tools/make_font_subset.py --input assets/fonts/src/NotoSansCJKsc-Regular.otf --output assets/fonts/ui-cjk.otf --mode common" >&2
    exit 1
fi

echo "==> merge -> $OUT"
python -m esptool --chip esp32s31 merge-bin \
    -o "$OUT" \
    --flash-mode dio --flash-freq 80m --flash-size 16MB \
    --pad-to-size 16MB \
    0x2000   build/bootloader/bootloader.bin \
    0x8000   build/partition_table/partition-table.bin \
    0x10000  build/sakura-pod.bin \
    0x490000 "$FONT"

echo "==> done: $OUT ($(du -h "$OUT" | cut -f1))"
' bash "$IDF_ACTIVATE" "$ROOT" "$FONT" "$OUT" "$SKIP_BUILD"
