#!/usr/bin/env python3
"""Host fault-injection regression for main/core/net/bt_audio_profile.c.

Compiles the REAL profile against a mock BT SDK / audio-service surface and
drives deterministic callback sequences: full-queue disconnect terminals, late
events after timeout, A2DP init OOM fenced host reset, incoming-claim collision,
PCM epoch/mono accounting, media ACK timeout, manual-disconnect silence latch,
AVRCP key dedup and remote-volume no-echo. Not a substitute for radio/HW tests.
"""
import argparse
import os
import shlex
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HERE = Path(__file__).resolve().parent / "bt_profile_test"
PROFILE = ROOT / "main/core/net/bt_audio_profile.c"

CASES = [
    "open_close_reopen", "queue_full_disconnect", "late_disconnect_after_timeout",
    "init_oom_host_reset", "incoming_claim_rejects_other", "pcm_epoch_mono",
    "pcm_start_flush_preserves_prebuffer", "pcm_short_read", "start_ack_timeout", "manual_disconnect_silence", "tg_key_dedup",
    "volume_remote_no_echo", "volume_first_connect",
    "volume_peer_ignores_absolute",
]


def build(directory, sanitize):
    exe = directory / "test_bt_profile"
    command = shlex.split(os.environ.get("CC", "cc")) + [
        "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-function", "-fno-omit-frame-pointer",
        "-I", str(HERE / "include"), "-I", str(ROOT / "main"),
        str(PROFILE), str(HERE / "host.c"), "-o", str(exe),
    ]
    if sanitize:
        command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-fno-pie", "-no-pie"]
    subprocess.run(command, check=True, capture_output=True, text=True)
    return exe


class BtProfileTests(unittest.TestCase):
    executable = None


def make_test(name):
    def test(self):
        env = os.environ.copy()
        env["ASAN_OPTIONS"] = "detect_leaks=1:halt_on_error=1:abort_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
        result = subprocess.run([str(self.executable), name], capture_output=True,
                                text=True, timeout=30, env=env)
        self.assertEqual(result.returncode, 0, f"{name}\n{result.stdout}{result.stderr}")
    return test


for case in CASES:
    setattr(BtProfileTests, "test_" + case, make_test(case))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-sanitize", action="store_true")
    args, remaining = parser.parse_known_args()
    with tempfile.TemporaryDirectory(prefix="bt-profile-test-") as tmp:
        try:
            BtProfileTests.executable = build(Path(tmp), not args.no_sanitize)
        except subprocess.CalledProcessError as exc:
            print(exc.stdout or "", file=sys.stderr)
            print(exc.stderr or "", file=sys.stderr)
            return 1
        result = unittest.main(argv=[sys.argv[0]] + remaining, exit=False).result
        print(f"Real bt_audio_profile C cases: {result.testsRun}; "
              f"sanitizers: {'off' if args.no_sanitize else 'ASan+UBSan+LSan'}; "
              "mock BT SDK, no radio/controller/DMA validation.")
        return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())