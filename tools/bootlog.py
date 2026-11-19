#!/usr/bin/env python3
"""抓取一块 ESP32 的完整启动日志（可选复位），保存到 logs/。

用法：
    python tools/bootlog.py --port /dev/ttyACM0 --seconds 25
    python tools/bootlog.py --reset esptool --out logs/boot-xxx.log

复位方法：
    dtr     打开串口后用 DTR/RTS 标准复位序列（默认，适配 USB-UART 与 USB-CDC）
    esptool 用 esptool 的 default-reset（端口需先关闭），再打开串口抓取
    none    不复位，只抓当前输出

依赖：pyserial（IDF 的 python 环境已随 esptool 安装）。
"""

import argparse
import datetime
import glob
import os
import shutil
import subprocess
import sys
import time


def find_port() -> str:
    for candidate in ("/dev/ttyACM0", "/dev/ttyUSB0"):
        if os.path.exists(candidate):
            return candidate
    matches = sorted(glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*"))
    if not matches:
        raise SystemExit("未找到串口（/dev/ttyACM* 或 /dev/ttyUSB*），请用 --port 指定")
    return matches[0]


def open_serial(port: str, baud: int, retries: float = 3.0):
    try:
        import serial
    except ImportError:
        raise SystemExit("缺少 pyserial：请在 IDF Python 环境中执行 pip install pyserial")

    deadline = time.time() + retries
    while True:
        try:
            return serial.Serial(port, baud, timeout=0.1)
        except Exception as exc:  # 端口刚被 idf.py flash 释放时可能短暂占用
            if time.time() >= deadline:
                raise SystemExit(f"打开串口失败：{exc}")
            time.sleep(0.2)


def reset_dtr(ser) -> None:
    """标准 EN 复位：RTS 拉低复位脚，松开后芯片从 flash 启动。"""
    try:
        ser.setDTR(False)
        ser.setRTS(True)
        time.sleep(0.12)
        ser.setRTS(False)
        time.sleep(0.06)
    except Exception as exc:
        print(f"[warn] DTR/RTS 复位失败：{exc}（继续抓当前输出）", file=sys.stderr)


def reset_esptool(port: str) -> None:
    cmd = [
        sys.executable, "-m", "esptool",
        "--port", port,
        "--before", "default-reset",
        "--after", "no-reset",
        "chip-id",
    ]
    print("[info] esptool reset:", " ".join(cmd), file=sys.stderr)
    subprocess.run(cmd, check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main() -> int:
    ap = argparse.ArgumentParser(description="ESP32 启动日志抓取")
    ap.add_argument("--port", default=None, help="串口，默认自动探测")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--seconds", type=float, default=25.0, help="抓取时长")
    ap.add_argument("--out", default=None, help="输出文件，默认 logs/boot-<时间>.log")
    ap.add_argument("--reset", choices=("dtr", "esptool", "none"), default="dtr")
    ap.add_argument("--echo", action=argparse.BooleanOptionalAction, default=True,
                    help="同时输出到终端（默认开启）")
    args = ap.parse_args()

    port = args.port or find_port()
    out = args.out or os.path.join(
        "logs", f"boot-{datetime.datetime.now():%Y%m%d-%H%M%S}.log")
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)

    if args.reset == "esptool":
        reset_esptool(port)
        ser = open_serial(port, args.baud)
    else:
        ser = open_serial(port, args.baud)
        ser.reset_input_buffer()
        if args.reset == "dtr":
            reset_dtr(ser)
            ser.reset_input_buffer()

    print(f"[info] {port} @ {args.baud}, 抓取 {args.seconds:.0f}s -> {out}", file=sys.stderr)
    deadline = time.time() + args.seconds
    total = 0
    with open(out, "wb") as fh:
        try:
            while time.time() < deadline:
                chunk = ser.read(4096)
                if not chunk:
                    continue
                fh.write(chunk)
                fh.flush()
                total += len(chunk)
                if args.echo:
                    sys.stdout.buffer.write(chunk)
                    sys.stdout.buffer.flush()
        except KeyboardInterrupt:
            print("\n[info] 用户中断，已保存当前日志", file=sys.stderr)
        finally:
            ser.close()

    latest = os.path.join(os.path.dirname(out) or ".", "latest.log")
    shutil.copyfile(out, latest)

    head = open(out, "rb").read(4096).decode("utf-8", "replace")
    boot_seen = ("ESP-ROM:" in head) or ("rst:0x" in head) or ("ESP32" in head)
    print(f"[done] {total} bytes, boot_banner={'yes' if boot_seen else 'no'} -> {out}",
          file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
