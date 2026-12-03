#!/usr/bin/env python3
"""把 dict_pinyin.dat + 小说专用 binfont 打包成 dict 分区镜像。

布局（相对 dict 分区起始）：
  0x000000 : dict_pinyin.dat（拼音输入法系统词典）
  0x120000 : 16B 头 "NFNT" + u32 len + u32 ver + u32 rsv，随后 novel_font.bin

用法：
  python tools/pack_novel_dict.py <dict_pinyin.dat> <novel_font.bin> <out.bin>
"""
import struct
import sys

FONT_OFF = 0x120000


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 1
    dict_path, font_path, out_path = sys.argv[1:4]
    d = open(dict_path, "rb").read()
    f = open(font_path, "rb").read()
    if len(d) > FONT_OFF:
        print(f"dict too large: {len(d)} > {FONT_OFF}")
        return 1
    img = bytearray(FONT_OFF)
    img[: len(d)] = d
    img += b"NFNT" + struct.pack("<III", len(f), 1, 0)
    img += f
    open(out_path, "wb").write(img)
    print(f"packed {out_path}: dict={len(d)} font={len(f)} total={len(img)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
