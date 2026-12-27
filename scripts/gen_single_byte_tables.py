#!/usr/bin/env python3
"""Writes src/core/single_byte_tables.inc: the code points of bytes 0x80-0xFF of each
single-byte encoding fbmp reads, from the Unicode mappings in Python's codecs.
Bytes without a character map to U+FFFD."""

import pathlib

ENCODINGS = [
    ("Windows1250", "cp1250"),
    ("Windows1251", "cp1251"),
    ("Windows1252", "cp1252"),
    ("Windows1253", "cp1253"),
    ("Windows1254", "cp1254"),
    ("Windows1255", "cp1255"),
    ("Windows1256", "cp1256"),
    ("Windows1257", "cp1257"),
    ("Windows1258", "cp1258"),
    ("Iso8859_1", "latin_1"),
    ("Iso8859_2", "iso8859_2"),
    ("Iso8859_7", "iso8859_7"),
    ("Iso8859_15", "iso8859_15"),
]


def code_points(codec):
    out = []
    for b in range(0x80, 0x100):
        try:
            out.append(ord(bytes([b]).decode(codec)))
        except UnicodeDecodeError:
            out.append(0xFFFD)
    return out


def main():
    lines = [
        "// Author: Ioannis Brant-Ioannidis",
        "",
        "// Generated from the Unicode mappings in Python's codecs (scripts/gen_single_byte_tables.py).",
        "// Code points of bytes 0x80-0xFF per single-byte encoding; 0xFFFD where a",
        "// byte has no character. Bytes 0x00-0x7F are ASCII in all of them.",
        "",
        "// clang-format off",
    ]
    for name, codec in ENCODINGS:
        values = code_points(codec)
        lines.append(f"inline constexpr uint16_t k{name}[128] = {{")
        for i in range(0, 128, 8):
            lines.append("    " + ", ".join(f"0x{v:04X}" for v in values[i : i + 8]) + ",")
        lines.append("};")
    lines.append("// clang-format on")
    target = (
        pathlib.Path(__file__).resolve().parent.parent / "src" / "core" / "single_byte_tables.inc"
    )
    target.write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
