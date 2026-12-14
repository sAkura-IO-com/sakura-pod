#!/usr/bin/env python3
"""TH08 ECL inspection / compilation helper.

Parses the original stage scripts (ecldata*.ecl) so they can be studied and
converted into the engine's compact native stage format.  This file intentionally
stays dependency-free (struct + pathlib only).

Usage:
    python tools/th08_ecl.py list th08.dat
    python tools/th08_ecl.py hist th08.dat ecldata1.ecl
    python tools/th08_ecl.py timeline th08.dat ecldata1.ecl
    python tools/th08_ecl.py dump th08.dat ecldata1.ecl 123
    python tools/th08_ecl.py sub th08.dat ecldata1.ecl 0 40
"""
from __future__ import annotations

import argparse
import collections
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from th08_light_assets import Archive  # noqa: E402

HEADER = 72


class Insn:
    __slots__ = ("time", "opcode", "size", "reserved", "difficulties",
                 "variable_mask", "args", "offset")

    def __init__(self, data: bytes, offset: int):
        (self.time, self.opcode, self.size, self.reserved, self.difficulties,
         self.variable_mask) = struct.unpack_from("<ihhBBH", data, offset)
        self.offset = offset
        self.args = []
        if self.size >= 16:
            self.args = list(struct.unpack_from(
                "<%dI" % ((self.size - 12) // 4), data, offset + 12))

    def __repr__(self) -> str:
        return (f"[{self.offset:04x}] t={self.time:6d} op={self.opcode:4d} "
                f"size={self.size:3d} mask={self.variable_mask:04x} "
                f"args={[hex(a) for a in self.args]}")


class TimelineInsn:
    __slots__ = ("time", "opcode", "size", "difficulties", "args", "offset")

    def __init__(self, data: bytes, offset: int):
        self.time, self.opcode, self.size, self.difficulties = \
            struct.unpack_from("<iHBB", data, offset)
        self.offset = offset
        self.args = []
        if self.size >= 12:
            self.args = list(struct.unpack_from(
                "<%dI" % ((self.size - 8) // 4), data, offset + 8))

    def __repr__(self) -> str:
        return (f"[{self.offset:04x}] t={self.time:6d} op={self.opcode:4d} "
                f"size={self.size:3d} args={[hex(a) for a in self.args]}")


class Ecl:
    def __init__(self, data: bytes):
        self.data = data
        (version, self.sub_count, self.timeline_count) = struct.unpack_from(
            "<Ihh", data, 0)
        if version != 0x800:
            raise ValueError(f"unexpected ECL version {version:#x}")
        self.timeline_offsets = list(struct.unpack_from(
            "<16I", data, 8))
        self.sub_offsets = list(struct.unpack_from(
            "<%dI" % self.sub_count, data, HEADER)) if self.sub_count else []
        self.subs: list[list[Insn]] = []
        for i in range(self.sub_count):
            start = self.sub_offsets[i]
            end = (self.sub_offsets[i + 1] if i + 1 < self.sub_count
                   else self.timeline_offsets[0])
            insns = []
            cursor = start
            while cursor < end:
                insn = Insn(data, cursor)
                insns.append(insn)
                cursor += insn.size
                if insn.opcode == -1:
                    break
            self.subs.append(insns)
        self.timelines: list[list[TimelineInsn]] = []
        for i in range(self.timeline_count):
            start = self.timeline_offsets[i]
            end = self.timeline_offsets[i + 1]
            insns = []
            cursor = start
            while cursor < end:
                insn = TimelineInsn(data, cursor)
                insns.append(insn)
                cursor += insn.size
                if insn.time < 0:
                    break
            self.timelines.append(insns)

    def label(self, offset: int) -> str:
        """Map a byte offset to a sub/instruction address."""
        for i, insns in enumerate(self.subs):
            for insn in insns:
                if insn.offset == offset:
                    return f"sub{i}+{insn.offset - insns[0].offset:04x}(t{insn.time})"
        return f"{offset:#x}"


def load(archive_path: Path, name: str) -> Ecl:
    archive = Archive(archive_path)
    return Ecl(archive.read(name))


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("command", choices=["list", "hist", "timeline", "sub",
                                            "dump", "sums"])
    parser.add_argument("archive", type=Path)
    parser.add_argument("ecl", nargs="?")
    parser.add_argument("args", nargs="*")
    ns = parser.parse_args()

    if ns.command == "list":
        archive = Archive(ns.archive)
        for name in sorted(archive.entries):
            if name.endswith(".ecl"):
                print(name, archive.entries[name][1])
        return

    ecl = load(ns.archive, ns.ecl)

    if ns.command == "sums":
        print(f"subs={ecl.sub_count} timelines={ecl.timeline_count}")
        total = sum(len(s) for s in ecl.subs)
        print(f"instructions={total}")
        sizes = sorted(((sum(i.size for i in s), i) for i, s in enumerate(ecl.subs)),
                       reverse=True)
        print("largest subs:", [(t, n) for t, n in sizes[:10]])
        return

    if ns.command == "hist":
        hist = collections.Counter()
        for insns in ecl.subs:
            for insn in insns:
                hist[insn.opcode] += 1
        for opcode, count in hist.most_common():
            print(f"op {opcode:4d}: {count}")
        print("--- timeline opcodes ---")
        thist = collections.Counter()
        for insns in ecl.timelines:
            for insn in insns:
                thist[insn.opcode] += 1
        for opcode, count in thist.most_common():
            print(f"top {opcode:4d}: {count}")
        return

    if ns.command == "timeline":
        index = int(ns.args[0]) if ns.args else 0
        for insn in ecl.timelines[index]:
            print(insn)
        return

    if ns.command == "sub":
        index = int(ns.args[0])
        limit = int(ns.args[1]) if len(ns.args) > 1 else 10 ** 9
        for insn in ecl.subs[index][:limit]:
            print(insn)
        return

    if ns.command == "dump":
        index = int(ns.args[0])
        for insn in ecl.subs[index]:
            print(insn)
        return


if __name__ == "__main__":
    main()
