#!/usr/bin/env python3
"""解析启动日志里的 [mem] 行，输出阶段内存表。

用法：
    python tools/mem_report.py                 # 读 logs/latest.log
    python tools/mem_report.py --log logs/boot-20261118-213000.log
"""

import argparse
import os
import re
import sys

PATTERN = re.compile(
    r"\[mem\] t=(?P<t>\d+)ms mark=(?P<mark>\S+) "
    r"int=(?P<int_free>\d+)/(?P<int_largest>\d+) "
    r"dma=(?P<dma_free>\d+)/(?P<dma_largest>\d+) "
    r"psram=(?P<psram_free>\d+) \| "
    r"d_int=(?P<d_int>-?\d+) d_ilg=(?P<d_ilg>-?\d+) "
    r"d_dma=(?P<d_dma>-?\d+) d_dlg=(?P<d_dlg>-?\d+) d_psram=(?P<d_psram>-?\d+) \| "
    r"lvgl_int=(?P<lvgl_int>\d+)B/(?P<lvgl_int_cnt>\d+) "
    r"psram=(?P<lvgl_psram>\d+)B/(?P<lvgl_psram_cnt>\d+) max=(?P<lvgl_max>\d+)B"
)


def kb(value: int) -> str:
    return f"{value / 1024:.1f}"


def mb(value: int) -> str:
    return f"{value / (1024 * 1024):.2f}"


def signed_kb(value: int) -> str:
    return f"{value / 1024:+.1f}"


def parse(path: str):
    rows = []
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            match = PATTERN.search(line)
            if match:
                rows.append({k: int(v) if k not in ("mark",) else v
                             for k, v in match.groupdict().items()})
    return rows


def main() -> int:
    ap = argparse.ArgumentParser(description="启动阶段内存表")
    ap.add_argument("--log", default=os.path.join("logs", "latest.log"))
    args = ap.parse_args()

    if not os.path.exists(args.log):
        print(f"找不到日志：{args.log}（先跑 tools/bootlog.py）", file=sys.stderr)
        return 1

    rows = parse(args.log)
    if not rows:
        print(f"{args.log} 里没有 [mem] 行（固件是否包含 mem_log？）", file=sys.stderr)
        return 1

    print(f"日志：{args.log}\n")
    print("| mark | t(ms) | 内部余量 KB | 内部最大块 KB | DMA 余量 KB | DMA 最大块 KB "
          "| PSRAM 余量 MB | Δ内部 KB | ΔDMA KB | ΔPSRAM KB |")
    print("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
    for row in rows:
        print("| {mark} | {t} | {int_free} | {int_largest} | {dma_free} | {dma_largest} "
              "| {psram} | {d_int} | {d_dma} | {d_psram} |".format(
                  mark=row["mark"], t=row["t"],
                  int_free=kb(row["int_free"]),
                  int_largest=kb(row["int_largest"]),
                  dma_free=kb(row["dma_free"]),
                  dma_largest=kb(row["dma_largest"]),
                  psram=mb(row["psram_free"]),
                  d_int=signed_kb(row["d_int"]),
                  d_dma=signed_kb(row["d_dma"]),
                  d_psram=signed_kb(row["d_psram"])))

    print("\n最大内部 RAM 消耗阶段（正数=该阶段用掉）：")
    consumers = sorted((r for r in rows if r["d_int"] > 0),
                       key=lambda r: r["d_int"], reverse=True)
    for row in consumers[:5]:
        print(f"  - {row['mark']}: {kb(row['d_int'])} KB")

    last = rows[-1]
    print(f"\n最后阶段 `{last['mark']}`：内部余量 {kb(last['int_free'])} KB，"
          f"最大连续块 {kb(last['int_largest'])} KB，"
          f"DMA 最大连续块 {kb(last['dma_largest'])} KB，"
          f"PSRAM 余量 {mb(last['psram_free'])} MB")
    print(f"LVGL 累计分配：内部 {kb(last['lvgl_int'])} KB / {last['lvgl_int_cnt']} 笔，"
          f"PSRAM {kb(last['lvgl_psram'])} KB / {last['lvgl_psram_cnt']} 笔，"
          f"内部最大单笔 {kb(last['lvgl_max'])} KB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
