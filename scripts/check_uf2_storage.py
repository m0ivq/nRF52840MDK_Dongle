"""Reject UF2 images that could overwrite the dongle's FIDO storage partition."""

import struct
import sys
from pathlib import Path

STORAGE_START = 0xCC000
STORAGE_END = 0xD0000
UF2_MAGIC_START0 = 0x0A324655
UF2_MAGIC_START1 = 0x9E5D5157
UF2_MAGIC_END = 0x0AB16F30


def check(path: Path) -> None:
    data = path.read_bytes()
    if not data or len(data) % 512:
        raise ValueError("UF2 file is empty or not a multiple of 512 bytes")

    for offset in range(0, len(data), 512):
        block = data[offset : offset + 512]
        magic0, magic1, flags, address, size = struct.unpack_from("<IIIII", block)
        magic_end = struct.unpack_from("<I", block, 508)[0]
        if (magic0, magic1, magic_end) != (
            UF2_MAGIC_START0,
            UF2_MAGIC_START1,
            UF2_MAGIC_END,
        ):
            raise ValueError(f"invalid UF2 block at file offset {offset:#x}")
        if size == 0 or size > 476:
            raise ValueError(f"invalid payload size at file offset {offset:#x}")
        if not flags & 1 and address < STORAGE_END and address + size > STORAGE_START:
            raise ValueError(
                f"UF2 block at {address:#x} overlaps FIDO storage "
                f"[{STORAGE_START:#x}, {STORAGE_END:#x})"
            )

    print(f"UF2 storage check passed: {path}")


if __name__ == "__main__":
    try:
        check(Path(sys.argv[1]))
    except (IndexError, OSError, ValueError) as exc:
        print(f"UF2 storage check failed: {exc}", file=sys.stderr)
        raise SystemExit(1) from exc

