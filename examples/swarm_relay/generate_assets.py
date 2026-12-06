"""Regenerate the original Swarm Relay sprites, bitmap font, and synthesized effects."""

from math import hypot, pi, sin
from pathlib import Path
from struct import pack
from wave import open as open_wave
from zlib import compress, crc32

ASSETS = Path(__file__).resolve().parent / "assets"
WIDTH, HEIGHT = 256, 96
pixels = bytearray(WIDTH * HEIGHT * 4)

WHITE = (255, 255, 255, 255)
MINT = (83, 247, 207, 255)
PALE = (209, 255, 239, 255)
INK = (14, 24, 42, 255)
CORAL = (255, 104, 124, 255)
PINK = (255, 168, 184, 255)
PURPLE = (168, 120, 255, 255)
LILAC = (226, 202, 255, 255)
GOLD = (255, 193, 85, 255)
CREAM = (255, 237, 170, 255)


def put(x, y, color):
    offset = (y * WIDTH + x) * 4
    pixels[offset:offset + 4] = bytes(color)


def texel(tile, x, y, color):
    put(tile % 8 * 32 + x, tile // 8 * 32 + y, color)


def polygon(tile, points, color):
    edges = list(zip(points, points[1:] + points[:1]))
    for y in range(32):
        for x in range(32):
            px, py = x + 0.5, y + 0.5
            crossings = sum(
                (a[1] > py) != (b[1] > py) and px < a[0] + (py - a[1]) * (b[0] - a[0]) / (b[1] - a[1])
                for a, b in edges
            )
            if crossings % 2:
                texel(tile, x, y, color)


def ring(tile, inner, outer, color):
    for y in range(32):
        for x in range(32):
            if inner <= hypot(x - 15.5, y - 15.5) < outer:
                texel(tile, x, y, color)


def draw_atlas():
    texel(0, 16, 16, WHITE)

    # The ship, drones, and direction marker face right in their source tiles.
    polygon(1, [(3, 4), (14, 8), (29, 16), (14, 24), (3, 28), (8, 16)], MINT)
    polygon(1, [(8, 10), (26, 16), (8, 22), (12, 16)], INK)
    polygon(1, [(14, 13), (23, 16), (14, 19)], PALE)
    polygon(1, [(3, 12), (8, 16), (3, 20), (4, 16)], PALE)

    polygon(2, [(5, 6), (12, 9), (20, 6), (27, 12), (29, 16),
                (27, 20), (20, 26), (12, 23), (5, 26), (8, 16)], CORAL)
    polygon(2, [(9, 13), (22, 10), (26, 16), (22, 22), (9, 19)], INK)
    polygon(2, [(18, 13), (25, 16), (18, 19)], PINK)

    polygon(3, [(3, 7), (15, 3), (29, 16), (15, 29), (3, 25), (12, 16)], PURPLE)
    polygon(3, [(11, 7), (20, 11), (27, 16), (20, 21), (11, 25), (15, 16)], INK)
    polygon(3, [(17, 12), (25, 16), (17, 20)], LILAC)

    polygon(4, [(16, 2), (29, 16), (16, 30), (3, 16)], GOLD)
    polygon(4, [(16, 6), (24, 16), (16, 22), (10, 16)], CREAM)
    polygon(4, [(3, 16), (10, 16), (16, 24), (23, 16), (29, 16), (16, 30)], (185, 98, 58, 255))

    ring(5, 14, 15.8, (255, 255, 255, 96))
    ring(5, 10.5, 12.0, WHITE)
    ring(5, 8.2, 10.5, (255, 255, 255, 48))
    polygon(5, [(16, 11), (21, 16), (16, 21), (11, 16)], WHITE)
    for x, y in [(15, 0), (30, 15), (15, 30), (0, 15)]:
        for dx in range(2):
            for dy in range(2):
                texel(5, x + dx, y + dy, WHITE)

    polygon(6, [(6, 5), (17, 16), (6, 27), (14, 27), (27, 16), (14, 5)], WHITE)
    polygon(7, [(16, 1), (20, 12), (31, 16), (20, 20), (16, 31),
                (12, 20), (1, 16), (12, 12)], WHITE)
    ring(8, 13.2, 14.8, WHITE)
    polygon(9, [(16, 1), (19, 13), (31, 16), (19, 19), (16, 31),
                (13, 19), (1, 16), (13, 13)], WHITE)

    # Five by seven uppercase glyphs, one five-bit row per number.
    glyphs = [
        (14,17,17,31,17,17,17), (30,17,17,30,17,17,30), (14,17,16,16,16,17,14),
        (30,17,17,17,17,17,30), (31,16,16,30,16,16,31), (31,16,16,30,16,16,16),
        (14,17,16,23,17,17,14), (17,17,17,31,17,17,17), (14,4,4,4,4,4,14),
        (7,2,2,2,18,18,12), (17,18,20,24,20,18,17), (16,16,16,16,16,16,31),
        (17,27,21,21,17,17,17), (17,25,21,19,17,17,17), (14,17,17,17,17,17,14),
        (30,17,17,30,16,16,16), (14,17,17,17,21,18,13), (30,17,17,30,20,18,17),
        (15,16,16,14,1,1,30), (31,4,4,4,4,4,4), (17,17,17,17,17,17,14),
        (17,17,17,17,17,10,4), (17,17,17,21,21,21,10), (17,17,10,4,10,17,17),
        (17,17,10,4,4,4,4), (31,1,2,4,8,16,31),
        (14,17,19,21,25,17,14), (4,12,4,4,4,4,14), (14,17,1,2,4,8,31),
        (30,1,1,14,1,1,30), (2,6,10,18,31,2,2), (31,16,16,30,1,1,30),
        (14,16,16,30,17,17,14), (31,1,2,4,8,8,8), (14,17,17,14,17,17,14),
        (14,17,17,15,1,1,14),
        (0,0,0,0,0,12,12), (1,1,2,4,8,16,16), (0,12,12,0,12,12,0),
        (0,0,0,31,0,0,0), (0,4,4,31,4,4,0), (4,4,4,4,4,0,4),
    ]
    for index, rows in enumerate(glyphs):
        x, y = index % 32 * 8, 72 + index // 32 * 10
        for row, bits in enumerate(rows):
            for col in range(5):
                if bits & (16 >> col):
                    put(x + col, y + row, WHITE)

    def png_chunk(name, data):
        return pack(">I", len(data)) + name + data + pack(">I", crc32(name + data))

    scanlines = b"".join(b"\0" + pixels[y * WIDTH * 4:(y + 1) * WIDTH * 4] for y in range(HEIGHT))
    (ASSETS / "atlas.png").write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", pack(">IIBBBBB", WIDTH, HEIGHT, 8, 6, 0, 0, 0))
        + png_chunk(b"IDAT", compress(scanlines, 9))
        + png_chunk(b"IEND", b"")
    )


def sound(name, notes):
    rate = 22050
    samples = bytearray()
    for start, end, duration in notes:
        phase = 0.0
        for index in range(round(rate * duration)):
            t = index / rate
            phase += 2 * pi * (start + (end - start) * t / duration) / rate
            envelope = min(1, t / 0.008) * (1 - t / duration) ** 1.4
            samples += pack("<h", round(14000 * envelope * (sin(phase) + 0.18 * sin(2 * phase))))
    with open_wave(str(ASSETS / f"{name}.wav"), "wb") as output:
        output.setparams((1, 2, rate, 0, "NONE", "not compressed"))
        output.writeframes(samples)


if __name__ == "__main__":
    ASSETS.mkdir(exist_ok=True)
    draw_atlas()
    sound("dash", [(600, 145, 0.17)])
    sound("spark", [(620, 1010, 0.085)])
    sound("hit", [(230, 70, 0.22)])
    sound("relay", [(392, 392, 0.09), (523, 523, 0.09), (659, 659, 0.09), (784, 784, 0.28)])
    sound("lost", [(330, 300, 0.15), (247, 205, 0.17), (165, 85, 0.28)])
