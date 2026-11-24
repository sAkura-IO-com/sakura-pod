#!/usr/bin/env python3
import argparse
import math
from pathlib import Path
import random

SIZE = 256
SEED = 0x5A17B10


def fft(values):
    n = len(values)
    j = 0
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j ^= bit
        if i < j:
            values[i], values[j] = values[j], values[i]
    length = 2
    while length <= n:
        angle = -2 * math.pi / length
        root = complex(math.cos(angle), math.sin(angle))
        for start in range(0, n, length):
            factor = 1 + 0j
            half = length // 2
            for i in range(half):
                a = values[start + i]
                b = values[start + i + half] * factor
                values[start + i] = a + b
                values[start + i + half] = a - b
                factor *= root
        length <<= 1


def fft2(values):
    for row in values:
        fft(row)
    columns = [[values[y][x] for y in range(SIZE)] for x in range(SIZE)]
    for column in columns:
        fft(column)
    for x in range(SIZE):
        for y in range(SIZE):
            values[y][x] = columns[x][y]


def ifft2(values):
    columns = [[values[y][x] for y in range(SIZE)] for x in range(SIZE)]
    for column in columns:
        column[:] = [v.conjugate() for v in column]
        fft(column)
        column[:] = [v.conjugate() / (SIZE * SIZE) for v in column]
    for x in range(SIZE):
        for y in range(SIZE):
            values[y][x] = columns[x][y]
    for row in values:
        row[:] = [v.conjugate() for v in row]
        fft(row)
        for x in range(SIZE):
            row[x] = row[x].conjugate() / (SIZE * SIZE)


def correlation(values, dx, dy):
    n = SIZE * SIZE
    mean = sum(sum(row) for row in values) / n
    covariance = sum((values[y][x] - mean) *
                     (values[(y + dy) % SIZE][(x + dx) % SIZE] - mean)
                     for y in range(SIZE) for x in range(SIZE))
    variance = sum((value - mean) ** 2 for row in values for value in row)
    return covariance / variance


def generate():
    rng = random.Random(SEED)
    spectrum = [[complex(rng.uniform(-0.5, 0.5), rng.uniform(-0.5, 0.5))
                 for _ in range(SIZE)] for _ in range(SIZE)]
    fft2(spectrum)
    for y in range(SIZE):
        fy = y if y <= SIZE // 2 else y - SIZE
        for x in range(SIZE):
            fx = x if x <= SIZE // 2 else x - SIZE
            radius = math.hypot(fx, fy)
            spectrum[y][x] *= radius / (SIZE / 2)
    ifft2(spectrum)
    field = [[spectrum[y][x].real for x in range(SIZE)] for y in range(SIZE)]
    order = sorted((field[y][x], y, x) for y in range(SIZE) for x in range(SIZE))
    noise = [[0] * SIZE for _ in range(SIZE)]
    for rank, (_, y, x) in enumerate(order):
        noise[y][x] = rank >> 8
    return noise


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    noise = generate()
    lines = ["#include \"gradient_noise.h\"", "",
             "const uint8_t gradient_noise[GRADIENT_NOISE_SIZE * GRADIENT_NOISE_SIZE] = {"]
    for row in noise:
        lines.append("    " + ", ".join(f"0x{value:02X}" for value in row) + ",")
    lines.extend(["};", ""])
    args.output.write_text("\n".join(lines))
    print(f"lag1 horizontal={correlation(noise, 1, 0):.4f} "
          f"vertical={correlation(noise, 0, 1):.4f} diagonal={correlation(noise, 1, 1):.4f}")
    for dx, dy in ((73, 151), (181, 67), (108, 172)):
        print(f"channel shift ({dx},{dy}) correlation={correlation(noise, dx, dy):.4f}")
    print(f"wrote {args.output} ({SIZE * SIZE} bytes)")


if __name__ == "__main__":
    main()
