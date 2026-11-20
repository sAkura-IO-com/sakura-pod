#!/usr/bin/env python3
"""tag_reader 真实 C 源码主机回归（ASan+UBSan）。

Python 生成 MP3/OGG/FLAC 二进制夹具，host.c 调用真实 tag_reader_read 校验。
重点覆盖扫描性能优化后的窗口化读取路径：小窗口命中、APIC 跳过、
大 Vorbis comment 扩展读、截断文件不越界。
"""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent


def syncsafe(n: int) -> bytes:
    return bytes([(n >> 21) & 0x7F, (n >> 14) & 0x7F, (n >> 7) & 0x7F, n & 0x7F])


def le32(n: int) -> bytes:
    return struct.pack("<I", n)


def id3v2(frames: bytes, ver: int = 3) -> bytes:
    return b"ID3" + bytes([ver, 0, 0]) + syncsafe(len(frames)) + frames


def frame_v23(fid: bytes, payload: bytes, syncsafe_size: bool = False) -> bytes:
    size = syncsafe(len(payload)) if syncsafe_size else struct.pack(">I", len(payload))
    return fid + size + b"\x00\x00" + payload


def frame_v22(fid: bytes, payload: bytes) -> bytes:
    return fid + len(payload).to_bytes(3, "big") + payload


def text(enc: int, s: str) -> bytes:
    if enc == 3:
        return bytes([3]) + s.encode("utf-8")
    if enc == 1:
        return bytes([1]) + b"\xff\xfe" + s.encode("utf-16-le") + b"\x00\x00"
    raise ValueError(enc)


def apic(size: int) -> bytes:
    payload = b"\x03image/jpeg\x00\x03\x00" + b"\x00" * size
    return frame_v23(b"APIC", payload)


def vorbis_comments(title: str, artist: str, pad: int = 0) -> bytes:
    vendor = b"test-vendor"
    entries = []
    if pad:
        entries.append(b"PAD=" + b"x" * pad)
    entries.append(("TITLE=" + title).encode("utf-8"))
    entries.append(("ARTIST=" + artist).encode("utf-8"))
    out = le32(len(vendor)) + vendor + le32(len(entries))
    for e in entries:
        out += le32(len(e)) + e
    return out


def ogg_page(payload: bytes, seq: int) -> bytes:
    segs = []
    n = len(payload)
    while n >= 255:
        segs.append(255)
        n -= 255
    segs.append(n)
    hdr = (b"OggS" + bytes([0, 0]) + b"\x00" * 8 + struct.pack("<I", 1) +
           struct.pack("<I", seq) + b"\x00" * 4 + bytes([len(segs)]) + bytes(segs))
    return hdr + payload


def build_fixtures(d: Path) -> None:
    # 1. 文本帧在前、大封面在后（窗口内命中即停）
    f = frame_v23(b"TIT2", text(3, "标题A")) + frame_v23(b"TPE1", text(3, "歌手A"))
    f += apic(200_000)
    (d / "v23_apic_after.mp3").write_bytes(id3v2(f) + b"\xff\xfb\x90\x00" * 64)

    # 2. 大封面在前、文本帧在后（窗口溢出 → 沿文件流 seek 跳过 APIC）
    f = apic(100_000)
    f += frame_v23(b"TIT2", text(3, "标题B")) + frame_v23(b"TPE1", text(3, "歌手B"))
    (d / "v23_text_after_apic.mp3").write_bytes(id3v2(f) + b"\xff\xfb\x90\x00" * 64)

    # 3. v2.4 syncsafe 帧长
    f = frame_v23(b"TIT2", text(3, "Title C"), True)
    f += frame_v23(b"TPE1", text(3, "Artist C"), True)
    (d / "v24.mp3").write_bytes(id3v2(f, ver=4) + b"\xff\xfb\x90\x00" * 64)

    # 4. v2.2 三字节帧
    f = frame_v22(b"TT2", text(3, "标题D")) + frame_v22(b"TP1", text(3, "歌手D"))
    (d / "v22.mp3").write_bytes(id3v2(f, ver=2) + b"\xff\xfb\x90\x00" * 64)

    # 5. UTF-16LE BOM
    f = frame_v23(b"TIT2", text(1, "标题E")) + frame_v23(b"TPE1", text(1, "歌手E"))
    (d / "v23_utf16.mp3").write_bytes(id3v2(f) + b"\xff\xfb\x90\x00" * 64)

    # 6. 仅 ID3v1
    v1 = b"TAG" + b"Title F".ljust(30, b"\x00") + b"Artist F".ljust(30, b"\x00")
    v1 += b"\x00" * (128 - len(v1))
    (d / "v1.mp3").write_bytes(b"\xff\xfb\x90\x00" * 64 + v1)

    # 7. 无标签
    (d / "none.mp3").write_bytes(b"\xff\xfb\x90\x00" * 128)

    # 8. 声明长度超过实际文件（截断）
    (d / "trunc.mp3").write_bytes(b"ID3\x03\x00\x00" + syncsafe(1000) + b"\x00" * 10)

    # 9. OGG 小 comment
    ident = ogg_page(b"\x01vorbis" + b"\x00" * 23, 0)
    comment = ogg_page(b"\x03vorbis" + vorbis_comments("OGG标题", "OGG歌手"), 1)
    (d / "small.ogg").write_bytes(ident + comment + ogg_page(b"\x00" * 64, 2))

    # 10. OGG 大 comment（>8KB 初始窗口，触发扩展读）
    big = vorbis_comments("大注释标题", "大注释歌手", pad=20_000)
    (d / "large.ogg").write_bytes(ident + ogg_page(b"\x03vorbis" + big, 1))

    # 11. OGG 截断（comment 中途结束）
    full = b"\x03vorbis" + vorbis_comments("不该出现", "不该出现")
    (d / "trunc.ogg").write_bytes(ident + ogg_page(full[: len(full) // 2], 1)[:40])

    # 12. FLAC 纯 fLaC
    vc = vorbis_comments("FLAC标题", "FLAC歌手")
    blk = bytes([0x84]) + len(vc).to_bytes(3, "big") + vc
    (d / "plain.flac").write_bytes(b"fLaC" + blk)

    # 13. FLAC 带 ID3 前缀
    prefix = id3v2(frame_v23(b"TIT2", text(3, "忽略我")))
    vc2 = vorbis_comments("前缀标题", "前缀歌手")
    blk2 = bytes([0x84]) + len(vc2).to_bytes(3, "big") + vc2
    (d / "id3.flac").write_bytes(prefix + b"fLaC" + blk2)


def main() -> int:
    cc = subprocess.run(["which", "gcc"], capture_output=True, text=True)
    if cc.returncode != 0:
        print("gcc not found", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="tag_reader_test_") as tmp:
        tmp = Path(tmp)
        fixtures = tmp / "fixtures"
        fixtures.mkdir()
        build_fixtures(fixtures)
        exe = tmp / "host"
        cmd = [
            "gcc", "-O1", "-g", "-fno-pie", "-no-pie",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-I", str(HERE / "tag_reader_test" / "include"),
            "-I", str(ROOT / "main"),
            str(HERE / "tag_reader_test" / "host.c"),
            str(ROOT / "main" / "core" / "music" / "tag_reader.c"),
            "-o", str(exe),
        ]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            print(r.stderr, file=sys.stderr)
            return r.returncode
        r = subprocess.run([str(exe), str(fixtures)], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        if r.returncode != 0:
            return r.returncode
    print("OK\nReal tag_reader C cases: 13; sanitizers: ASan+UBSan. "
          "Synthetic fixtures only; no SD/FATFS timing claim.")
    return 0


if __name__ == "__main__":
    sys.exit(main())