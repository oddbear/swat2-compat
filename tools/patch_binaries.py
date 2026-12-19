"""Apply the SWAT 2 compatibility byte patches to the game binaries.

Every patch states the exact original bytes. The script refuses to touch a
file whose bytes match neither the original nor the patched form, so it can
safely be re-run (already-applied patches are skipped).

Usage:  python tools/patch_binaries.py [GAME_DIR] [--revert]

GAME_DIR defaults to the folder above this script (when the repository files
are copied into the game folder).
"""
import os
import struct
import sys

GAME_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# (file, virtual address, original bytes, patched bytes, description)
PATCHES = [
    (
        "TileEngine.dll", 0x1000965C, bytes.fromhex("7411"), bytes.fromhex("EB11"),
        "VerifyCapabilities: skip the 'This program requires an 8 bit display mode' "
        "check (je -> jmp). The ddraw.dll compatibility layer provides 8-bit "
        "surfaces on any desktop colour depth.",
    ),
    (
        "TileEngine.dll", 0x10009683, bytes.fromhex("7415"), bytes.fromhex("EB15"),
        "VerifyCapabilities: skip the 'Swat II performs best in 640x480' message box "
        "that appears on every start on any modern resolution (je -> jmp).",
    ),
]


def va_to_offset(data, va):
    """Translate a virtual address to a file offset using the PE section table."""
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    image_base = struct.unpack_from("<I", data, pe + 24 + 28)[0]
    rva = va - image_base
    sec = pe + 24 + opt_size
    for i in range(nsec):
        vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, sec + i * 40 + 8)
        if vaddr <= rva < vaddr + max(vsize, raw_size):
            return raw_ptr + (rva - vaddr)
    raise ValueError("VA 0x%08X not in any section" % va)


def main():
    revert = "--revert" in sys.argv
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    game_dir = os.path.abspath(args[0]) if args else GAME_DIR
    files = {}
    for name, va, orig, new, desc in PATCHES:
        path = os.path.join(game_dir, name)
        if path not in files:
            with open(path, "rb") as f:
                files[path] = bytearray(f.read())
        data = files[path]
        off = va_to_offset(data, va)
        cur = bytes(data[off:off + len(orig)])
        want, have_done = (orig, new) if revert else (new, orig)
        if cur == want:
            print("  [skip]  %s @%08X already %s" % (name, va, "original" if revert else "patched"))
        elif cur == have_done:
            data[off:off + len(orig)] = want
            print("  [%s] %s @%08X: %s" % ("revert" if revert else "patch ", name, va, desc))
        else:
            print("  [FAIL]  %s @%08X: unexpected bytes %s - unknown file version, nothing written"
                  % (name, va, cur.hex()))
            return 1
    for path, data in files.items():
        with open(path, "wb") as f:
            f.write(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
