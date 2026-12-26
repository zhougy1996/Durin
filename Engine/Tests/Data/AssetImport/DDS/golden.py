"""Synthetic DDS fixtures. Run with an output directory under Build/."""

import json
from pathlib import Path
import struct
import sys


def blocks():
    # Name, DXGI code, block hex, expected uniform texel (byte, float or half bits).
    red = "00f8000000000000"
    yield "red", 71, red, [255, 0, 0, 255]
    yield "cutout", 71, "0000ffffffffffff", [0, 0, 0, 0]
    yield "nibbles", 74, "aa" * 8 + red, [255, 0, 0, 170]
    yield "alpha", 77, "5500000000000000" + red, [255, 0, 0, 85]
    yield "scalar", 80, "8800000000000000", [136]
    low, high = "8000000000000000", "7f00000000000000"
    yield "signed", 81, low, [-1.0]
    yield "pair", 83, low + high, [128, 127]
    yield "signed_pair", 84, low + high, [-1.0, 1.0]
    # BC6H mode 11. All indices select endpoint zero, RGB stored in 10 bits each.
    for name, fmt, rgb, half in [
        ("hdr", 95, (1023, 512, 0), [0x7BFF, 0x3E0F, 0]),
        ("signed_hdr", 96, (-512, 511, -256), [0xFBFF, 0x7BFF, 0xBE1F]),
    ]:
        word = 3 | sum((v & 1023) << (5 + 10 * i) for i, v in enumerate(rgb))
        yield name, fmt, word.to_bytes(16, "little").hex(), half
    # Zero endpoints in modes 0..3 have implicit opaque alpha.
    for mode in range(8):
        yield f"mode{mode}", 98, (1 << mode).to_bytes(16, "little").hex(), [
            0, 0, 0, 255 if mode < 4 else 0
        ]
    # Mode 6, endpoint zero has a shared low bit of one.
    word = 64 | (1 << 63) | sum(v << (7 + 14 * i) for i, v in enumerate((127, 0, 32, 63)))
    yield "mode6_color", 98, word.to_bytes(16, "little").hex(), [255, 1, 65, 127]


def dds(width, height, payload, *, dxgi=0, fourcc=b"DX10", pitch=0, cube=False,
        masks=None, alpha=0):
    """Pack one mip using legacy channel masks, a FourCC or a DX10 header."""
    flags = 0x1007 | (8 if pitch else 0x80000)
    if masks:
        bits, r, g, b, a = masks
        flags_rgb = 0x20000 if bits < 32 else 0x40
        pixel = [32, flags_rgb | int(bool(a)), 0, bits, r, g, b, a]
    else:
        pixel = [32, 4, int.from_bytes(fourcc, "little"), 0, 0, 0, 0, 0]
    header = [124, flags, height, width, pitch or len(payload), 0, 1] + [0] * 11
    caps = [0x1008 if cube else 0x1000, 0xfe00 if cube else 0, 0, 0, 0]
    ext = struct.pack("<5I", dxgi, 3, 0, 1, alpha) if dxgi else b""
    return b"DDS " + struct.pack("<31I", *header, *pixel, *caps) + ext + payload


def generate(directory):
    directory.mkdir(parents=True, exist_ok=True)
    expected = {}

    def add(name, data, **result):
        (directory / f"{name}.dds").write_bytes(data)
        expected[name] = result

    for name, fmt, block, texel in blocks():
        data = dds(4, 4, bytes.fromhex(block), dxgi=fmt)
        add(name, data, dxgi=fmt, uniform=texel)
    red = bytes.fromhex("00f8000000000000")
    add("legacy", dds(4, 4, red, fourcc=b"DXT1"), uniform=[255, 0, 0, 255])
    add("short", dds(4, 4, red, dxgi=71)[:-1], reject="truncated")
    add("premult", dds(4, 4, bytes(8) + red, fourcc=b"DXT2"), reject="alpha")
    add("opaque_conflict", dds(4, 4, bytes(8) + red, dxgi=77, alpha=3), reject="alpha")
    add("srgb", dds(4, 4, red, dxgi=72), role="color", transfer="srgb")
    add("normal", dds(4, 4, bytes.fromhex("8000000000000000ff00000000000000"), dxgi=83),
        role="normal", transfer="linear", xy=[128, 255])
    bgra = (32, 0xff0000, 0xff00, 0xff, 0xff000000)
    rgba = (32, 0xff, 0xff00, 0xff0000, 0xff000000)
    for name, masks, texel in [
        ("rgba", rgba, [1, 2, 3, 4]),
        ("bgra", bgra, [3, 2, 1, 4]),
        ("bgrx", (*bgra[:4], 0), [3, 2, 1, 255]),
    ]:
        add(name, dds(1, 1, bytes([1, 2, 3, 4]), pitch=4, masks=masks), uniform=texel)
    add("g16", dds(1, 1, bytes([0x34, 0x12]), pitch=2, masks=(16, 65535, 0, 0, 0)),
        gray=[0x1234])
    rows = bytes([1, 2, 3, 99, 4, 5, 6, 99])
    add("padded", dds(3, 2, rows, pitch=4, masks=(8, 255, 0, 0, 0)), gray=[1, 2, 3, 4, 5, 6])
    add("bad_pitch", dds(3, 2, rows, pitch=2, masks=(8, 255, 0, 0, 0)), reject="pitch")
    # Red identifies face, green identifies row, blue identifies column.
    faces = bytes(v for f in range(6) for y in range(2) for x in range(2)
                  for v in (x, y, f, 255))
    add("cube", dds(2, 2, faces, pitch=8, cube=True, masks=bgra),
        faces=["+X", "-X", "+Y", "-Y", "+Z", "-Z"], rgba=["face", "y", "x", 255])
    (directory / "expected.json").write_bytes((json.dumps(expected, indent=2) + "\n").encode())


if __name__ == "__main__":
    generate(Path(sys.argv[1]))
