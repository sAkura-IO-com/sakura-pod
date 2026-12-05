#!/usr/bin/env bash
# 生成大范围预烘焙位图字体包（LVGL bin 格式），打包为 assets/fonts/novel-fonts.fpk
# 烧录到 assets 分区（0x410000，7.9MB），由 assets.c + lv_binfont_create_from_buffer 加载。
# 覆盖：ASCII + 全角/CJK 标点 + GB2312 全部 6763 字 + 常见网文/繁体字 + 日文假名。
set -euo pipefail

cd "$(dirname "$0")/.."

FONT="${FONT:-assets/fonts/src/NotoSansCJKsc-Regular.otf}"
OUT_DIR="assets/fonts/bin"
OUT_FPK="assets/fonts/novel-fonts.fpk"
CHARSET_OUT="assets/fonts/novel_charset.txt"

if [[ ! -f "$FONT" ]]; then
    echo "找不到字体：$FONT" >&2
    exit 1
fi

mkdir -p "$OUT_DIR"

python3 - "$CHARSET_OUT" <<'PY'
import glob, re, sys

chars = set()
# 1. GB2312 全部一/二级汉字（6763 字）
for b1 in range(0xB0, 0xF8):
    for b2 in range(0xA1, 0xFF):
        if b1 == 0xD7 and 0xFA <= b2 <= 0xFE:
            continue
        try:
            chars.add(bytes([b1, b2]).decode("gb2312"))
        except UnicodeDecodeError:
            pass

# 2. GBK 常用补充字（含常见繁体、网文高频字、人名地名用字）
#    取 U+4E00..U+9FA5 中 GBK 编码范围（约 20902 字中的高频部分：GB2312 + Big5 常用 5401 字 + 源码文案）
for b1 in range(0xA4, 0xC7):
    for b2 in list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF)):
        try:
            ch = bytes([b1, b2]).decode("big5")
            if '\u4e00' <= ch <= '\u9fff':
                chars.add(ch)
        except UnicodeDecodeError:
            pass

# 3. CJK 标点、全角符号、常用符号、假名
for start, end in [
    (0x00A0, 0x00FF),  # Latin-1 (· × ÷ ° 等)
    (0x2000, 0x206F),  # 通用标点（— … ‘ ’ “ ” •）
    (0x2190, 0x21FF),  # 箭头
    (0x2500, 0x257F),  # 制表符
    (0x3000, 0x303F),  # CJK 标点（、。〈〉《》「」『』【】）
    (0x3040, 0x30FF),  # 日文平假名 + 片假名
    (0xFF00, 0xFFEF),  # 全角 ASCII/标点（！？：；（））
]:
    for cp in range(start, end + 1):
        chars.add(chr(cp))

# 4. 合并曲库字符集与源码中文字符串
for path in ["assets/fonts/playlist_charset.txt"]:
    try:
        chars.update(open(path, encoding="utf-8").read())
    except FileNotFoundError:
        pass

for f in glob.glob("main/**/*.c", recursive=True) + glob.glob("main/**/*.cpp", recursive=True):
    if "/fonts/" in f:
        continue
    text = open(f, encoding="utf-8", errors="ignore").read()
    for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', text):
        for ch in m.group(1):
            if ord(ch) > 0x7F:
                chars.add(ch)

# 过滤控制字符
filtered = sorted(c for c in chars if ord(c) >= 0x20 and c not in "\r\n\t")
with open(sys.argv[1], "w", encoding="utf-8") as fp:
    fp.write("".join(filtered))
print(f"生成字符集：{len(filtered)} 个非 ASCII 字符 -> {sys.argv[1]}")
PY

SYMS="$(cat "$CHARSET_OUT")"
SIZES=(14 16 18 20 24 32)

for sz in "${SIZES[@]}"; do
    out_bin="$OUT_DIR/font_${sz}.bin"
    echo "==> 生成 ${sz}px 2bpp bin 字体..."
    npx --yes lv_font_conv \
        --font "$FONT" --size "$sz" --bpp 2 --no-compress --no-kerning \
        --range 0x20-0x7E --symbols "$SYMS" \
        --format bin \
        -o "$out_bin"
done

python3 - "$OUT_FPK" "$OUT_DIR" "${SIZES[@]}" <<'PY'
import os, struct, sys

out_fpk = sys.argv[1]
out_dir = sys.argv[2]
sizes = [int(x) for x in sys.argv[3:]]

blobs = []
for sz in sizes:
    p = os.path.join(out_dir, f"font_{sz}.bin")
    data = open(p, "rb").read()
    blobs.append((sz, data))

dict_path = "/home/sakura/lvgl_pinyin_ime/data/dict/dict_pinyin.dat"
if os.path.exists(dict_path):
    blobs.append((0x44494354, open(dict_path, "rb").read()))

header_size = 8 + 12 * len(blobs)
offset = header_size
entries = []
for sz, data in blobs:
    entries.append((sz, offset, len(data)))
    offset += len(data)

with open(out_fpk, "wb") as fp:
    fp.write(b"FPK1")
    fp.write(struct.pack("<I", len(blobs)))
    for sz, off, length in entries:
        fp.write(struct.pack("<III", sz, off, length))
    for _, data in blobs:
        fp.write(data)

total = os.path.getsize(out_fpk)
print(f"打包完成：{out_fpk} ({total / 1024 / 1024:.2f} MB, {total} bytes)")
for sz, off, length in entries:
    print(f"  {sz:2d}px: offset={off:8d} size={length / 1024:6.1f} KB")
PY
