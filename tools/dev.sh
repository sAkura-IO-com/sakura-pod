#!/usr/bin/env bash
# 一键：构建 -> 烧录 -> 抓完整启动日志 -> 出阶段内存表。
# 用法：
#   ./tools/dev.sh                 # 默认 /dev/ttyACM0
#   PORT=/dev/ttyUSB0 ./tools/dev.sh
#   SKIP_FLASH=1 ./tools/dev.sh    # 只构建 + 抓当前运行日志
set -euo pipefail

cd "$(dirname "$0")/.."

PORT="${PORT:-/dev/ttyACM0}"
CAPTURE_SECONDS="${CAPTURE_SECONDS:-25}"
IDF_ACTIVATE="${IDF_ACTIVATE:-/home/sakura/.espressif/tools/activate_idf_v6.1.sh}"

# IDF 的 activate 脚本用 $0 判断是否被 source：直接 source 时会误判成"被执行"。
# 因此在子 bash 里把 $0 设成 bash 再 source，随后执行本脚本需要的命令。
# 同时临时关闭 nounset（activate 内部会读未定义的 ZSH_VERSION）。
run_idf() {
    bash -c 'set +u; source "$1" >/dev/null 2>&1; set -u; shift; exec "$@"' \
        bash "$IDF_ACTIVATE" "$@"
}

mkdir -p logs

echo "==> build"
run_idf idf.py build

if [[ "${SKIP_FLASH:-0}" != "1" ]]; then
    echo "==> flash ($PORT)"
    run_idf idf.py -p "$PORT" flash
    sleep 0.3
fi

STAMP="$(date +%Y%m%d-%H%M%S)"
LOG="logs/boot-${STAMP}.log"

echo "==> capture ${CAPTURE_SECONDS}s -> $LOG"
run_idf python tools/bootlog.py --port "$PORT" --seconds "$CAPTURE_SECONDS" \
    --out "$LOG" --no-echo

echo "==> report"
run_idf python tools/mem_report.py --log "$LOG"
