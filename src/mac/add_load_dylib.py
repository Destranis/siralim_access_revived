#!/usr/bin/env python3
"""Adds an LC_LOAD_DYLIB command to one architecture slice of a Mach-O binary.

Used by the macOS installer to make SiralimUltimate load libsiralimaccess.dylib by itself
(no DYLD_INSERT_LIBRARIES needed, so Steam launches the mod too). The command is written into
the free padding after the load commands; the file is not moved. Re-sign the binary afterwards.

    add_load_dylib.py <binary> <dylib path> [arm64|x86_64]
"""
import struct
import sys

LC_LOAD_DYLIB = 0xC
CPU_ARM64 = 0x0100000C
CPU_X86_64 = 0x01000007
FAT_MAGIC = 0xCAFEBABE
FAT_CIGAM = 0xBEBAFECA


def patch_slice(data, base, path, arch_name):
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds = struct.unpack_from("<IiiIII", data, base)
    if magic != 0xFEEDFACF:
        raise SystemExit("not a 64-bit Mach-O slice")
    if filetype != 2:
        raise SystemExit("not an executable")
    off = base + 32
    first_section = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmdsize < 8:
            raise SystemExit("bad load command")
        if cmd == 0x19:  # LC_SEGMENT_64
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            for k in range(nsects):
                so = struct.unpack_from("<I", data, off + 72 + 80 * k + 48)[0]
                if so and (first_section is None or so < first_section):
                    first_section = so
        off += cmdsize
    # Already present?
    off = base + 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd in (LC_LOAD_DYLIB, 0x18, 0x1F, 0x20):
            name = data[off + 24:off + cmdsize].split(b"\0", 1)[0].decode("utf-8", "replace")
            if name == path:
                print("already linked:", path)
                return
        off += cmdsize
    name = path.encode("utf-8") + b"\0"
    cmdsize = (24 + len(name) + 7) & ~7
    end = 32 + sizeofcmds
    if first_section is not None and end + cmdsize > first_section:
        raise SystemExit("no free space after the load commands")
    if base + end + cmdsize > len(data):
        raise SystemExit("binary too short")
    struct.pack_into("<IIIIII", data, base + end,
                     LC_LOAD_DYLIB, cmdsize, 24, 2, 0x00010000, 0x00010000)
    data[base + end + 24:base + end + 24 + len(name)] = name
    struct.pack_into("<II", data, base + 16, ncmds + 1, sizeofcmds + cmdsize)
    print("added LC_LOAD_DYLIB %s to %s slice" % (path, arch_name))


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    path, dylib = sys.argv[1], sys.argv[2]
    want = sys.argv[3] if len(sys.argv) > 3 else "arm64"
    data = bytearray(open(path, "rb").read())
    magic = struct.unpack_from(">I", data, 0)[0]
    if magic == FAT_MAGIC:
        n = struct.unpack_from(">I", data, 4)[0]
        for i in range(n):
            cputype, cpusubtype, off, size, align = struct.unpack_from(">iiIII", data, 8 + 20 * i)
            name = "arm64" if cputype == CPU_ARM64 else "x86_64" if cputype == CPU_X86_64 else hex(cputype)
            if name == want:
                patch_slice(data, off, dylib, name)
                break
        else:
            raise SystemExit("architecture %s not found" % want)
    else:
        magic_le = struct.unpack_from("<I", data, 0)[0]
        if magic_le != 0xFEEDFACF:
            raise SystemExit("not a Mach-O binary")
        cputype = struct.unpack_from("<i", data, 4)[0]
        name = "arm64" if cputype == CPU_ARM64 else "x86_64" if cputype == CPU_X86_64 else "?"
        patch_slice(data, 0, dylib, name)
    open(path, "wb").write(data)


if __name__ == "__main__":
    main()
