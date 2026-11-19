#!/usr/bin/env python3
"""把中日韩字体裁成设备可用的子集（TinyTTF 运行时渲染用）。

默认覆盖：
  ASCII + Latin-1、常用标点、CJK 标点、全角字符
  平假名/片假名（U+3040-30FF）
  韩文音节（U+AC00-D7A3）
  CJK 统一汉字（U+4E00-9FFF，20992 字）

用法：
  python tools/make_font_subset.py \
      --input assets/fonts/NotoSansCJKsc-Regular.otf \
      --output assets/fonts/ui-cjk.otf

需要 fonttools：python -m pip install fonttools
"""

import argparse
import os
import sys


def build_unicodes(mode: str):
    ranges = [
        (0x0020, 0x007E),  # ASCII
        (0x00A0, 0x00FF),  # Latin-1
        (0x2000, 0x206F),  # General Punctuation
        (0x3000, 0x303F),  # CJK Symbols and Punctuation
        (0x3040, 0x30FF),  # Hiragana + Katakana
        (0xFF00, 0xFFEF),  # Halfwidth and Fullwidth Forms
    ]
    if mode == "common":
        # 常用档：汉字只取 GB2312 / JIS 常用区间（体积更小）
        ranges += [
            (0x4E00, 0x9FA5),  # CJK Unified Ideographs
            (0xAC00, 0xD7A3),  # Hangul Syllables
        ]
    else:
        ranges += [
            (0x4E00, 0x9FFF),  # CJK Unified Ideographs（全量）
            (0x3400, 0x4DBF),  # CJK Extension A
            (0xAC00, 0xD7A3),  # Hangul Syllables
            (0xF900, 0xFAFF),  # CJK Compatibility Ideographs
        ]

    unicodes = set()
    for start, end in ranges:
        unicodes.update(range(start, end + 1))
    return unicodes


def main() -> int:
    ap = argparse.ArgumentParser(description="生成中日韩字体子集")
    ap.add_argument("--input", required=True)
    ap.add_argument("--output", required=True)
    ap.add_argument("--mode", choices=("common", "full"), default="full")
    args = ap.parse_args()

    try:
        from fontTools import subset
    except ImportError:
        print("缺少 fonttools：python -m pip install fonttools", file=sys.stderr)
        return 1

    if not os.path.exists(args.input):
        print(f"找不到输入字体：{args.input}", file=sys.stderr)
        return 1

    unicodes = build_unicodes(args.mode)
    options = subset.Options()
    options.layout_features = []      # 中日韩不需要复杂排版，去掉 GSUB/GPOS
    options.hinting = False           # 去掉 hinting，减小体积
    options.desubroutinize = False    # CFF 子程序保留（stb 分支支持）
    options.name_IDs = ["*"]
    options.name_legacy = False
    options.notdef_outline = True
    options.recommended_glyphs = True
    options.glyph_names = False
    options.drop_tables += ["DSIG", "kern"]

    font = subset.load_font(args.input, options)
    subsetter = subset.Subsetter(options=options)
    subsetter.populate(unicodes=unicodes)
    subsetter.subset(font)

    os.makedirs(os.path.dirname(args.output) or ".", exist_ok=True)
    subset.save_font(font, args.output, options)

    in_size = os.path.getsize(args.input)
    out_size = os.path.getsize(args.output)
    print(f"输入 {args.input}  {in_size / 1024 / 1024:.2f} MB")
    print(f"输出 {args.output}  {out_size / 1024 / 1024:.2f} MB "
          f"（{out_size / 1024:.0f} KB）")
    print(f"字符集 {len(unicodes)} 个码位，模式 {args.mode}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
