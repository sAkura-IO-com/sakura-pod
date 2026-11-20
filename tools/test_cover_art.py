#!/usr/bin/env python3
"""Host extraction regression: python3 tools/test_cover_art.py [--sanitize] [-v]."""

import json
import os
from pathlib import Path
import shlex
import struct
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SANITIZE = "--sanitize" in sys.argv
if SANITIZE:
    sys.argv.remove("--sanitize")

OK, NOT_FOUND, INVALID_SIZE, INVALID_RESPONSE, NO_MEM = range(5)
MAX_JPEG = 2 * 1024 * 1024
MAX_TAG = 4 * 1024 * 1024
MAX_PICTURE = MAX_JPEG + 4096
FRONT = b"\xff\xd8front-cover\xff\xd9"
BACK = b"\xff\xd8back-cover\xff\xd9"
FOLDER = b"\xff\xd8folder-cover\xff\xd9"


def be32(value):
    return struct.pack(">I", value)


def synchsafe(value):
    return bytes((value >> shift) & 127 for shift in (21, 14, 7, 0))


def frame(version, payload, name=None, size=None, flags=0):
    name = name or (b"PIC" if version == 2 else b"APIC")
    size = len(payload) if size is None else size
    if version == 2:
        return name + size.to_bytes(3, "big") + payload
    encoded = synchsafe(size) if version == 4 else be32(size)
    return name + encoded + flags.to_bytes(2, "big") + payload


def picture(version, jpeg=FRONT, kind=3, encoding=0, desc=None):
    if desc is None:
        desc = b"\0\0" if encoding in (1, 2) else b"\0"
    mime = b"JPG" if version == 2 else b"image/jpeg\0"
    return bytes([encoding]) + mime + bytes([kind]) + desc + jpeg


def tag(version, body, flags=0, declared=None, footer=True):
    size = len(body) if declared is None else declared
    fields = bytes([version, 0, flags]) + synchsafe(size)
    suffix = b"3DI" + fields if version == 4 and flags & 0x10 and footer else b""
    return b"ID3" + fields + body + suffix


HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static size_t read_calls, read_requested, bytes_read, max_read, seek_calls;
static size_t alloc_attempts, max_alloc, live_bytes, peak_bytes, blocks;
static size_t fail_alloc, fail_read, fail_seek;
static bool fail_stat;
static struct { void *ptr; size_t size; } allocations[32];

static size_t counted_read(void *ptr, size_t size, size_t count, FILE *file)
{
    size_t requested = size * count;
    read_calls++;
    read_requested += requested;
    if (requested > max_read) max_read = requested;
    if (fail_read == read_calls && count) count--;
    size_t actual = fread(ptr, size, count, file);
    bytes_read += actual * size;
    return actual;
}

static int counted_seek(FILE *file, long offset, int whence)
{
    if (++seek_calls == fail_seek) return -1;
    return fseek(file, offset, whence);
}

static int counted_stat(int fd, struct stat *st)
{
    return fail_stat ? -1 : fstat(fd, st);
}

static void *counted_malloc(size_t size)
{
    alloc_attempts++;
    if (size > max_alloc) max_alloc = size;
    if (fail_alloc && alloc_attempts >= fail_alloc) return NULL;
    void *ptr = malloc(size);
    assert(ptr != NULL);
    for (size_t i = 0; i < 32; i++) {
        if (!allocations[i].ptr) {
            allocations[i].ptr = ptr;
            allocations[i].size = size;
            live_bytes += size;
            blocks++;
            if (live_bytes > peak_bytes) peak_bytes = live_bytes;
            return ptr;
        }
    }
    abort();
}

static void counted_free(void *ptr)
{
    if (!ptr) return;
    for (size_t i = 0; i < 32; i++) {
        if (allocations[i].ptr == ptr) {
            live_bytes -= allocations[i].size;
            blocks--;
            allocations[i].ptr = NULL;
            free(ptr);
            return;
        }
    }
    abort(); /* Also checks that the returned buffer is an allocation base. */
}

void *heap_caps_malloc(size_t size, unsigned caps)
{
    (void)caps;
    return counted_malloc(size);
}

static void discard_log(const char *tag_name, const char *format, ...)
{
    (void)tag_name;
    (void)format;
}

#define fread counted_read
#define fseek counted_seek
#define fstat counted_stat
#define malloc counted_malloc
#define free counted_free
#include "core/music/cover_art.c"
#undef fread
#undef fseek
#undef fstat
#undef malloc
#undef free

static bool matches(const char *path, const uint8_t *out, uint32_t len)
{
    if (strcmp(path, "-") == 0) return out == NULL && len == 0;
    if (!out) return false;
    FILE *file = fopen(path, "rb");
    assert(file);
    uint8_t buf[4096];
    size_t offset = 0, got;
    bool equal = true;
    while ((got = fread(buf, 1, sizeof(buf), file)) != 0) {
        if (offset + got > len || memcmp(buf, out + offset, got) != 0) {
            equal = false;
            break;
        }
        offset += got;
    }
    fclose(file);
    return equal && offset == len;
}

int main(int argc, char **argv)
{
    assert(argc == 9);
    fail_alloc = strtoul(argv[5], NULL, 10);
    fail_read = strtoul(argv[6], NULL, 10);
    fail_seek = strtoul(argv[7], NULL, 10);
    fail_stat = strtoul(argv[8], NULL, 10) != 0;
    uint8_t *out = NULL;
    uint32_t len = 0;
    esp_err_t err = strcmp(argv[1], "id3") == 0
        ? ca_id3_find(argv[2], &out, &len)
        : cover_art_find(argv[2], &out, &len);
    bool equal = matches(argv[3], out, len);
    assert(blocks == (out ? 1u : 0u));
    size_t retained_bytes = live_bytes;
    cover_art_free(out);
    cover_art_free(NULL);
    assert(live_bytes == 0 && blocks == 0);
    printf("{\"error\":%d,\"equal\":%s,\"length\":%u,"
           "\"read_calls\":%zu,\"read_requested\":%zu,\"bytes_read\":%zu,"
           "\"max_read\":%zu,\"seek_calls\":%zu,\"alloc_attempts\":%zu,"
           "\"max_alloc\":%zu,\"peak_bytes\":%zu,\"retained_bytes\":%zu}\n",
           err, equal ? "true" : "false", (unsigned)len,
           read_calls, read_requested, bytes_read, max_read, seek_calls,
           alloc_attempts, max_alloc, peak_bytes, retained_bytes);
    return err == atoi(argv[4]) && equal ? 0 : 1;
}
'''


class CoverArtTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="cover-art-test-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.work = Path(cls.tmp.name)
        (cls.work / "esp_err.h").write_text(
            "#pragma once\ntypedef int esp_err_t;\n"
            "#define ESP_OK 0\n#define ESP_ERR_NOT_FOUND 1\n"
            "#define ESP_ERR_INVALID_SIZE 2\n#define ESP_ERR_INVALID_RESPONSE 3\n"
            "#define ESP_ERR_NO_MEM 4\n#define ESP_ERR_INVALID_ARG 5\n",
            encoding="ascii",
        )
        (cls.work / "esp_heap_caps.h").write_text(
            "#pragma once\n#include <stddef.h>\n"
            "#define MALLOC_CAP_SPIRAM 1\n#define MALLOC_CAP_8BIT 2\n"
            "void *heap_caps_malloc(size_t size, unsigned caps);\n",
            encoding="ascii",
        )
        (cls.work / "esp_log.h").write_text(
            "#pragma once\n"
            + "".join(f"#define ESP_LOG{level}(...) discard_log(__VA_ARGS__)\n"
                      for level in "DIW"),
            encoding="ascii",
        )
        source = cls.work / "harness.c"
        source.write_text(HARNESS, encoding="ascii")
        cls.exe = cls.work / "cover_art_test"
        command = shlex.split(os.environ.get("CC", "cc")) + [
            "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O1", "-g",
            "-Wall", "-Wextra", "-Werror",
            "-I", str(cls.work), "-I", str(ROOT / "main"),
            str(source), "-o", str(cls.exe),
        ]
        if SANITIZE:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                        "-fno-pie", "-no-pie"]
        subprocess.run(command, check=True, timeout=60)

    def check(self, data, expected=None, error=None, public=False, files=None,
              extension="mp3", fail_alloc=0, fail_read=0, fail_seek=0, fail_stat=0):
        if error is None:
            error = OK if expected is not None else NOT_FOUND
        with tempfile.TemporaryDirectory(dir=self.work) as tmp:
            directory = Path(tmp)
            song = directory / ("song." + extension)
            if data is not None:
                song.write_bytes(data)
            for name, content in (files or {}).items():
                (directory / name).write_bytes(content)
            expected_path = "-"
            if expected is not None:
                expected_file = directory / "expected.bin"
                expected_file.write_bytes(expected)
                expected_path = str(expected_file)
            run = subprocess.run(
                [str(self.exe), "public" if public else "id3", str(song),
                 expected_path, str(error), str(fail_alloc), str(fail_read),
                 str(fail_seek), str(fail_stat)],
                capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            return json.loads(run.stdout)

    def test_versions_encodings_and_buffer_reuse(self):
        descriptions = [
            (0, b"latin description\0"),
            (1, b"\xff\xfeA\0\0\x01\0\0"),
            (2, b"\x01\0\0A\0\0"),
            (3, "cover \u00e9".encode("utf-8") + b"\0"),
        ]
        for version in (2, 3, 4):
            for encoding, desc in descriptions:
                with self.subTest(version=version, encoding=encoding):
                    payload = picture(version, encoding=encoding, desc=desc)
                    stats = self.check(tag(version, frame(version, payload)), FRONT)
                    self.assertEqual(stats["alloc_attempts"], 1)
                    self.assertEqual(stats["peak_bytes"], len(payload))
                    self.assertEqual(stats["retained_bytes"], len(payload))

    def test_front_priority_and_first_other_fallback(self):
        for version in (2, 3, 4):
            back = frame(version, picture(version, BACK, kind=4))
            other = frame(version, picture(version, FOLDER, kind=0))
            front = frame(version, picture(version))
            with self.subTest(version=version):
                self.check(tag(version, back + other + front), FRONT)
                self.check(tag(version, back + other), BACK)
                stats = self.check(tag(version, front + back), FRONT)
                self.assertEqual(stats["alloc_attempts"], 1)

    def test_large_unrelated_frames_and_padding_are_not_read(self):
        for version in (2, 3, 4):
            name = b"COM" if version == 2 else b"COMM"
            unrelated = frame(version, b"x" * (3 * 1024 * 1024), name=name)
            payload = picture(version, BACK, kind=4)
            body = unrelated + frame(version, payload) + b"\0" * (512 * 1024)
            stats = self.check(tag(version, body), BACK)
            header_size = 6 if version == 2 else 10
            self.assertEqual(stats["read_requested"], 10 + 3 * header_size + len(payload))
            self.assertEqual(stats["peak_bytes"], len(payload))
            self.assertEqual(stats["alloc_attempts"], 1)
            print(f"\nv2.{version}: tag={len(body) + 10} bytes, "
                  f"fread={stats['bytes_read']} bytes, peak={stats['peak_bytes']} bytes")
            stats = self.check(tag(version, unrelated + b"\0" * (512 * 1024)))
            self.assertEqual(stats["read_requested"], 10 + 2 * header_size)
            self.assertEqual(stats["alloc_attempts"], 0)

    def test_front_stops_before_later_frames(self):
        payload = picture(3)
        body = frame(3, payload) + frame(3, b"x" * (3 * 1024 * 1024), name=b"PRIV")
        stats = self.check(tag(3, body), FRONT)
        self.assertEqual(stats["read_requested"], 20 + len(payload))
        self.assertEqual(stats["seek_calls"], 0)

    def test_extended_headers_and_footer(self):
        extended_headers = [
            (3, be32(6) + b"\0" * 6),
            (3, be32(10) + b"\x80\0" + b"\0" * 8),
            (4, synchsafe(6) + b"\x01\0"),
            (4, synchsafe(12) + b"\x01\x20\x05" + b"\0" * 5),
        ]
        for version, ext in extended_headers:
            with self.subTest(version=version, ext=ext):
                payload = picture(version)
                self.check(tag(version, ext + frame(version, payload), flags=0x40), FRONT)
        body = frame(4, picture(4))
        self.check(tag(4, body, flags=0x10), FRONT)
        self.check(tag(4, body, flags=0x10, footer=False), error=INVALID_RESPONSE)
        self.check(tag(4, b"\0" * 10, flags=0x10))

    def test_invalid_extended_header_sizes(self):
        for version in (3, 4):
            for size in (0, 1, 4, 5, 10000):
                with self.subTest(version=version, size=size):
                    encoded = synchsafe(size) if version == 4 else be32(size)
                    body = encoded + b"\0" * 6 + frame(version, picture(version))
                    self.check(tag(version, body, flags=0x40), error=INVALID_SIZE)
            for ext in (b"\0", b"\xff" * 4, b"\0\0\0\x80"):
                self.check(tag(version, ext, flags=0x40), error=INVALID_SIZE)
        body = b"\x80\0\0\x06\x01\0" + frame(4, picture(4))
        self.check(tag(4, body, flags=0x40), error=INVALID_SIZE)

    def test_missing_non_id3_and_truncated_headers(self):
        self.check(None)
        for data in (b"", b"ID3", b"not an ID3 header", b"ID3\x03\0\0\0\0\0"):
            self.check(data)

    def test_invalid_versions_flags_and_header_sizes(self):
        for version in (0, 1, 5, 255):
            self.check(tag(version, frame(3, picture(3))), error=INVALID_RESPONSE)
        data = bytearray(tag(3, frame(3, picture(3))))
        data[4] = 255
        self.check(data, error=INVALID_RESPONSE)
        for version in (2, 3, 4):
            for flags in (0x80, 0x01):
                self.check(tag(version, frame(version, picture(version)), flags=flags),
                           error=INVALID_RESPONSE)
            for offset in range(6, 10):
                data = bytearray(tag(version, frame(version, picture(version))))
                data[offset] |= 0x80
                self.check(data, error=INVALID_SIZE)
            self.check(tag(version, b""), error=INVALID_SIZE)
            self.check(tag(version, b"", declared=MAX_TAG), error=INVALID_SIZE)
        self.check(tag(2, frame(2, picture(2)), flags=0x40), error=INVALID_RESPONSE)
        self.check(tag(3, frame(3, picture(3)), flags=0x10), error=INVALID_RESPONSE)
        for version in (3, 4):
            self.check(tag(version, frame(version, picture(version)), flags=0x20), FRONT)

    def test_maximum_tag_and_jpeg(self):
        stats = self.check(tag(3, b"\0" * (MAX_TAG - 10)))
        self.assertEqual(stats["read_requested"], 20)
        self.assertEqual(stats["alloc_attempts"], 0)
        self.check(tag(3, b"\0" * (MAX_TAG - 9)), error=INVALID_SIZE)
        jpeg = b"\xff\xd8" + b"j" * (MAX_JPEG - 2)
        self.check(tag(3, frame(3, picture(3, jpeg))), jpeg)
        self.check(tag(3, frame(3, picture(3, jpeg + b"x"))))

    def test_oversized_picture_frame_is_skipped(self):
        oversized = picture(3, b"\xff\xd8" + b"x" * MAX_PICTURE)
        good = frame(3, picture(3))
        stats = self.check(tag(3, frame(3, oversized) + good), FRONT)
        self.assertEqual(stats["alloc_attempts"], 1)
        self.assertEqual(stats["read_requested"], 30 + len(picture(3)))
        # The frame limit includes MIME and description, not only JPEG bytes.
        payload = picture(3, desc=b"d" * (MAX_PICTURE - len(picture(3))) + b"\0")
        self.assertEqual(len(payload), MAX_PICTURE)
        self.check(tag(3, frame(3, payload)), FRONT)
        self.check(tag(3, frame(3, payload + b"x")))

    def test_truncated_tag_cannot_hide_behind_front_or_seek(self):
        for version in (2, 3, 4):
            good = frame(version, picture(version))
            self.check(tag(version, good, declared=len(good) + 128),
                       error=INVALID_RESPONSE)
            data = tag(version, good + b"\0" * 100)
            self.check(data[:-1], error=INVALID_RESPONSE)
            name = b"COM" if version == 2 else b"COMM"
            unrelated = frame(version, b"x" * 100, name=name)
            self.check(tag(version, unrelated)[:-1], error=INVALID_RESPONSE)
            self.check(tag(version, good)[:-1], error=INVALID_RESPONSE)

    def test_zero_length_and_out_of_tag_frame_sizes(self):
        for version in (2, 3, 4):
            good = frame(version, picture(version))
            back = frame(version, picture(version, BACK, kind=4))
            zero = frame(version, b"")
            self.check(tag(version, zero + good), error=INVALID_SIZE)
            self.check(tag(version, back + zero + good), BACK)
            bad = frame(version, b"", size=1000)
            self.check(tag(version, bad) + good + b"audio" * 300, error=INVALID_SIZE)
            self.check(tag(version, back + bad), BACK)
        self.check(tag(3, frame(3, b"", size=0xFFFFFFFF)), error=INVALID_SIZE)
        self.check(tag(2, frame(2, b"", size=0xFFFFFF)), error=INVALID_SIZE)
        for offset in range(4, 8):
            bad = bytearray(frame(4, picture(4)))
            bad[offset] |= 0x80
            self.check(tag(4, bad), error=INVALID_SIZE)

    def test_padding_and_short_frame_header(self):
        for version in (2, 3, 4):
            good = frame(version, picture(version))
            self.check(tag(version, b"\0" * 10 + good))
            self.check(tag(version, b"AP"))
            back = frame(version, picture(version, BACK, kind=4))
            self.check(tag(version, back + b"AP"), BACK)
            bad_id = b"aIC" if version == 2 else b"aPIC"
            self.check(tag(version, frame(version, picture(version), name=bad_id)),
                       error=INVALID_RESPONSE)

    def test_unsupported_frame_formats_are_skipped(self):
        for version, flags in ((3, (0x80, 0x40, 0x20)),
                               (4, (0x40, 0x08, 0x04, 0x02, 0x01))):
            for flag in flags:
                with self.subTest(version=version, flag=flag):
                    unsupported = frame(version, picture(version), flags=flag)
                    back = frame(version, picture(version, BACK, kind=4))
                    stats = self.check(tag(version, unsupported + back), BACK)
                    self.assertEqual(stats["alloc_attempts"], 1)
            status = 0xE000 if version == 3 else 0x7000
            self.check(tag(version, frame(version, picture(version), flags=status)), FRONT)

    def test_invalid_picture_payloads(self):
        for version in (2, 3, 4):
            prefix = b"\0JPG" if version == 2 else b"\0image/jpeg\0"
            invalid = [b"\0", prefix, prefix + b"\x03", prefix + b"\x03\0",
                       picture(version, b"\x89PNG\r\n"),
                       picture(version, desc=b"unterminated"),
                       picture(version, b"", encoding=1, desc=b"\xff\xfeA"),
                       picture(version, b"", encoding=2, desc=b"\0A")]
            if version != 2:
                invalid.append(b"\0image/jpeg-without-terminator")
            for payload in invalid:
                with self.subTest(version=version, payload=payload):
                    bad = frame(version, payload)
                    self.check(tag(version, bad))
                    self.check(tag(version, bad + frame(version, picture(version))), FRONT)

    def test_allocation_and_io_failures(self):
        data = tag(3, frame(3, picture(3)))
        self.check(data, error=NO_MEM, fail_alloc=1)
        self.check(data, fail_read=1)
        for read in (2, 3):
            self.check(data, error=INVALID_RESPONSE, fail_read=read)
        self.check(data, error=INVALID_RESPONSE, fail_stat=1)
        unrelated = frame(3, b"ignored", name=b"TIT2")
        self.check(tag(3, unrelated + frame(3, picture(3))),
                   error=INVALID_RESPONSE, fail_seek=1)
        ext = be32(6) + b"\0" * 6
        data = tag(3, ext + frame(3, picture(3)), flags=0x40)
        self.check(data, error=INVALID_RESPONSE, fail_seek=1)
        self.check(data, error=INVALID_RESPONSE, fail_read=2)
        back = frame(3, picture(3, BACK, kind=4))
        data = tag(3, back + frame(3, picture(3)))
        self.check(data, BACK, fail_alloc=2)
        self.check(data, BACK, fail_read=5)

    def test_directory_fallback_and_embedded_priority(self):
        files = {"cover.jpg": FOLDER, "folder.jpg": BACK}
        good = tag(3, frame(3, picture(3)))
        self.check(good, FRONT, public=True, files=files, extension="MP3")
        for invalid in (b"not mp3", tag(3, frame(3, b"")), good[:-1],
                        tag(3, frame(3, picture(3)), flags=0x80),
                        tag(4, b"\x80\0\0\x06\x01\0", flags=0x40)):
            self.check(invalid, FOLDER, public=True, files=files)
            self.check(invalid, public=True)
        self.check(b"audio", FOLDER, public=True, files={"COVER.JPEG": FOLDER})
        self.check(b"audio", FOLDER, public=True, files={"random.jpg": FOLDER})
        self.check(b"audio", public=True, files={"one.jpg": FRONT, "two.jpg": BACK})
        self.check(b"audio", public=True, files={"cover.jpg": b"not JPEG"})
        self.check(b"audio", public=True, files={"cover.png": b"\x89PNG"})
        self.check(b"audio", FOLDER, public=True, files=files, extension="aac")


if __name__ == "__main__":
    unittest.main()
