#!/usr/bin/env python3
"""
Build a patched KeyLab Essential mk3 firmware package (.kle3) from the
official Arturia firmware 1.2.1 package plus the KLX extension blob.

    python3 patch_kle3.py Keylab_Essential_3__1_2_1.kle3 -o KLE3_1_2_1_klx.kle3

The official file is NOT redistributed: you download it from arturia.com
yourself; this script verifies it byte-for-byte before patching.
"""
import argparse, hashlib, io, json, os, struct, sys, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
LOAD = 0x08007800
HDR = 64
KLX_BASE = 0x08036C00
KLX_LIMIT = 0x0803C000
STOCK_PAYLOAD_SHA256 = "c083043225fb6bd7fb4db5bf160b740bf8da7618781d892bbb41ecd41d4927f9"  # payload of the official 1.2.1 images (all three identical)
STOCK_PAYLOAD_LEN = 0x2F344


def bl(src, dst):
    """Thumb-2 BL encoding (src = address of the BL instruction)."""
    off = dst - (src + 4)
    assert -(1 << 24) <= off < (1 << 24) and off % 2 == 0
    s = (off >> 24) & 1
    i1 = (off >> 23) & 1
    i2 = (off >> 22) & 1
    imm10 = (off >> 12) & 0x3FF
    imm11 = (off >> 1) & 0x7FF
    j1 = (~i1 ^ s) & 1
    j2 = (~i2 ^ s) & 1
    hw1 = 0xF000 | (s << 10) | imm10
    hw2 = 0xD000 | (j1 << 13) | (j2 << 11) | imm11
    return struct.pack("<HH", hw1, hw2)


def load_syms(path):
    syms = {}
    for line in open(path):
        a, t, n = line.split()
        syms[n] = int(a, 16)
    return syms


def patch_payload(payload, blob, syms):
    p = bytearray(payload)

    def w32(addr, old, new):
        o = addr - LOAD
        cur = struct.unpack_from("<I", p, o)[0]
        assert cur == old, f"{addr:#x}: expected {old:#x}, found {cur:#x}"
        struct.pack_into("<I", p, o, new)

    def wbl(addr, old_target, new_target):
        o = addr - LOAD
        assert bytes(p[o:o + 4]) == bl(addr, old_target), f"BL at {addr:#x} not as expected"
        p[o:o + 4] = bl(addr, new_target)

    T = lambda n: syms[n] | 1
    # 1) MIDI output router function pointers (literal pool of the init function 0x0800C010)
    w32(0x0800C25C, 0x0800BB89, T("klx_push_din"))   # entry 0: DIN
    w32(0x0800C260, 0x0800B92D, T("klx_push_mcu"))   # entry 2: MCU/HUI stream
    w32(0x0800C268, 0x0800B8E1, T("klx_push_usb"))   # entries 1/3/6: USB cable 0/3/2
    # 2) USB stream vtable 0x080304E8: read() and isEmpty()
    w32(0x080304EC, 0x0800BB1D, T("klx_stream_read"))
    w32(0x080304F0, 0x0800BA0D, T("klx_stream_isempty"))
    # 3) USB-MIDI receive: BL demux -> BL klx_usb_rx
    wbl(0x0800BEB4, 0x0800C3C8, syms["klx_usb_rx"])
    # 4) Reset_Handler: BL __libc_init_array -> BL klx_init (which calls it)
    wbl(0x08008DEE, 0x0802EA74, syms["klx_init"])
    # 5) _sbrk: keep heap below 0x20020000 (stack top 0x20024000 - 0x4000)
    w32(0x0800859C, 0x00000400, 0x00004000)

    assert len(p) <= KLX_BASE - LOAD
    p += b"\xFF" * (KLX_BASE - LOAD - len(p))
    p += blob
    p += b"\xFF" * ((-len(p)) % 8)
    assert LOAD + len(p) <= KLX_LIMIT, "extension too large"
    return bytes(p)


def fix_header(hdr, new_len):
    h = bytearray(hdr)
    assert struct.unpack_from("<I", h, 6)[0] == STOCK_PAYLOAD_LEN
    struct.pack_into("<I", h, 6, new_len)
    h[63] = (-sum(h[:63])) & 0xFF
    assert sum(h) & 0xFF == 0
    return bytes(h)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("kle3", help="official Keylab_Essential_3__1_2_1.kle3")
    ap.add_argument("-o", "--out", default="Keylab_Essential_3__1_2_1_klx.kle3")
    ap.add_argument("--blob", default=os.path.join(HERE, "build", "klx.bin"))
    ap.add_argument("--syms", default=os.path.join(HERE, "build", "klx.sym"))
    a = ap.parse_args()

    blob = open(a.blob, "rb").read()
    syms = load_syms(a.syms)
    zin = zipfile.ZipFile(a.kle3)
    info = json.loads(zin.read("info.json"))
    if info.get("version_number") != "1.2.1":
        sys.exit(f"only firmware 1.2.1 is supported, got {info.get('version_number')}")

    out = io.BytesIO()
    zout = zipfile.ZipFile(out, "w", zipfile.ZIP_STORED)
    zout.writestr(zin.getinfo("info.json"), zin.read("info.json"))
    for img in info["images"]:
        raw = zin.read(img["file_name"])
        hdr, payload = raw[:HDR], raw[HDR:]
        h = hashlib.sha256(payload).hexdigest()
        if h != STOCK_PAYLOAD_SHA256:
            sys.exit(f"{img['file_name']}: payload hash {h} does not match stock 1.2.1")
        new = patch_payload(payload, blob, syms)
        zi = zin.getinfo(img["file_name"])
        zout.writestr(zi, fix_header(hdr, len(new)) + new)
        print(f"{img['file_name']}: {len(payload)} -> {len(new)} bytes")
    zout.close()
    open(a.out, "wb").write(out.getvalue())
    print("written", a.out)


if __name__ == "__main__":
    main()
