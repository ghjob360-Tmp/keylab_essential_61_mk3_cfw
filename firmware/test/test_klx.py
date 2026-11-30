#!/usr/bin/env python3
"""
End-to-end tests of the patched image in emulation.

    python3 -I test/test_klx.py build/Keylab_Essential_3__1_2_1_klx.kle3
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu import Emu, load_payload

KLX_SYM = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "klx.sym")
SYM = {l.split()[2]: int(l.split()[0], 16) for l in open(KLX_SYM)}

ROUTER = 0x20002CDC          # MIDI output router (7 x {obj, fn})
ROUTER_SEND = 0x0800BF8C     # send(router, packed_msg, port_mask)
MIDI_INIT = 0x0800C010       # builds router + streams
USBMIDI = 0x20002914         # USB MIDI tx scheduler
FLUSH = 0x0800E69E           # flush(sched, now)
REGISTER = 0x0800E686        # register(sched, stream)
STREAMS = [0x20005EFC, 0x20003DC8, 0x20005FD4, 0x20003FC8, 0x20005F1C, 0x20003DA8]
USB_RX = 0x0800BEAC          # rx(data, len)  -> (patched) klx_usb_rx -> stock demux
MCU_STREAM = 0x20003DC8

PASS = FAIL = 0
def check(name, cond, info=""):
    global PASS, FAIL
    if cond: PASS += 1; print("  ok  ", name)
    else: FAIL += 1; print("  FAIL", name, info)


# ------------------------------------------------------------ helpers
def sx(cmd, payload=b""):
    return bytes([0xF0, 0x7D, 0x4B, 0x4C, cmd]) + bytes(payload) + b"\xF7"

def usb_packets(cable, data):
    """MIDI byte stream (sysex only here) -> USB-MIDI packets, like a host would."""
    out = b""
    i = 0
    while i < len(data):
        chunk = data[i:i + 3]
        end = 0xF7 in chunk
        if end:
            chunk = chunk[:chunk.index(0xF7) + 1]
            cin = 4 + len(chunk)
        else:
            cin = 4
        out += bytes([(cable << 4) | cin]) + chunk + b"\x00" * (3 - len(chunk))
        i += len(chunk)
    return out

def decode_usb(tx_list):
    """USB packets -> list of (cable, bytes) MIDI messages (sysex reassembled)."""
    msgs, sx_acc = [], {}
    for buf in tx_list:
        for i in range(0, len(buf), 4):
            h, a, b, c = buf[i:i + 4]
            cable, cin = h >> 4, h & 15
            n = {0x4: 3, 0x5: 1, 0x6: 2, 0x7: 3, 0xF: 1, 0x2: 2, 0x3: 3}.get(cin, 3)
            if cin in (0x8, 0x9, 0xA, 0xB, 0xE): n = 3
            if cin in (0xC, 0xD): n = 2
            data = bytes([a, b, c])[:n]
            if cin == 0x4 or (cin in (5, 6, 7) and (cable in sx_acc)):
                sx_acc.setdefault(cable, b"")
                sx_acc[cable] += data
                if cin != 0x4:
                    msgs.append((cable, sx_acc.pop(cable)))
            else:
                msgs.append((cable, data))
    return msgs

def nib(bs):
    return bytes(x for b in bs for x in (b >> 4, b & 15))

def unnib(bs):
    return bytes((bs[i] << 4) | bs[i + 1] for i in range(0, len(bs), 2))

def rule(src, st, stmask, d1mode=0, d1=0, d1hi=0, d2mode=0, d2a=0, d2b=0, dst=2, tpl=b"", flags=1):
    r = bytes([flags, src, st, stmask, d1, d1mode, d1hi, d2mode, d2a, d2b, dst, len(tpl)]) + tpl
    return r + b"\x00" * (64 - len(r))

def make_cfg(rules, enabled=1):
    body = b"".join(rules) + b"\x00" * (64 * (31 - len(rules)))
    hdr = bytearray(struct.pack("<IBBBB6sH", 0x31584C4B, 1, len(rules), enabled, 0, b"\0" * 6, 0))
    cfg = bytearray(hdr + body + b"\x00" * (2048 - 16 - 31 * 64))
    s = sum(cfg[:14]) + sum(cfg[16:])
    struct.pack_into("<H", cfg, 14, s & 0xFFFF)
    return bytes(cfg)


MIN_SP = [0x20023F00]

class Rig:
    def __init__(self, payload):
        self.e = e = Emu(payload)
        import unicorn
        from unicorn.arm_const import UC_ARM_REG_SP
        e.uc.hook_add(unicorn.UC_HOOK_CODE,
                      lambda uc, a, sz, u: MIN_SP.append(min(MIN_SP.pop(), uc.reg_read(UC_ARM_REG_SP))),
                      begin=0x08036C00, end=0x0803C000)
        e.call(SYM["klx_init"])
        e.call(MIDI_INIT)
        for s in STREAMS: e.call(REGISTER, USBMIDI, s)
        self.t = 1000

    def flush(self, n=40):
        for _ in range(n):
            self.t += 10
            self.e.call(FLUSH, USBMIDI, self.t)

    def host_send(self, data, cable=0):
        pk = usb_packets(cable, data)
        for i in range(0, len(pk), 64):
            blk = pk[i:i + 64]
            a = 0x20023000
            self.e.write(a, blk)
            self.e.call(USB_RX, a, len(blk))

    def kb_send(self, msg3, mask):
        packed = msg3[0] | (msg3[1] << 8) | (msg3[2] << 16)
        self.e.call(ROUTER_SEND, ROUTER, packed, mask)

    def mcu_send(self, msg3):
        # what DAW-mode code does: router entry 2 {obj, fn}
        obj, fn = self.e.r32(ROUTER + 0x10), self.e.r32(ROUTER + 0x14)
        a = 0x20023100
        self.e.write(a, bytes(msg3))
        self.e.call(fn, obj, a)

    def take(self):
        self.flush()
        m = decode_usb(self.e.usb_tx); self.e.usb_tx.clear()
        d = list(self.e.din_tx); self.e.din_tx.clear()
        return m, d

    def upload(self, cfg):
        for idx in range(32):
            self.host_send(sx(0x03, bytes([idx]) + nib(cfg[idx * 64:(idx + 1) * 64])))
            self.flush(6)
        self.host_send(sx(0x04))
        m, _ = self.take()
        return m


def main(kle3):
    hdr, payload = load_payload(kle3)
    print("header checksum:", sum(hdr) & 0xFF == 0)

    print("[1] init + router wiring")
    r = Rig(payload); e = r.e
    ent = [(e.r32(ROUTER + 8 * i), e.r32(ROUTER + 8 * i + 4)) for i in range(7)]
    check("router entry0 -> klx_push_din", ent[0][1] == SYM["klx_push_din"] | 1, ent)
    check("router entry1/3/6 -> klx_push_usb", all(ent[i][1] == SYM["klx_push_usb"] | 1 for i in (1, 3, 6)))
    check("router entry2 -> klx_push_mcu", ent[2][1] == SYM["klx_push_mcu"] | 1)
    check("router entry4/5 untouched", ent[4][1] == 0x0800BA63 and ent[5][1] == 0x0800B979)

    print("[2] stock behaviour with empty config")
    r.kb_send(b"\x90\x3C\x64", 0x03)      # note on -> DIN + USB
    m, d = r.take()
    check("note reaches USB cable 0", (0, b"\x90\x3C\x64") in m, m)
    check("note reaches DIN", d == [b"\x90\x3C\x64"], d)
    r.mcu_send(b"\x90\x5E\x7F")            # DAW mode PLAY press
    m, d = r.take()
    check("MCU play reaches cable 2", (2, b"\x90\x5E\x7F") in m, m)

    print("[3] HELLO")
    e.spy_demux = True
    r.host_send(sx(0x01)); m, _ = r.take()
    hello = [x for c, x in m if x[:5] == b"\xF0\x7D\x4B\x4C\x41"]
    check("HELLO reply", len(hello) == 1 and hello[0][5:8] == b"\x01\x00\x00", m)
    check("our sysex hidden from stock parser", e.demux_rx == [], e.demux_rx)
    r.host_send(bytes([0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x02, 0x00, 0xF7]))
    check("foreign (Arturia) sysex still reaches stock parser", len(e.demux_rx) == 1, e.demux_rx)
    e.demux_rx.clear()

    print("[4] upload rules: DAW transport -> MMC, fader CC -> sysex with value")
    cfg = make_cfg([
        # MCU Play press (note 0x5E, vel>0) on MCU port -> MMC PLAY on USB + DIN, block original
        rule(src=0x04, st=0x90, stmask=0xFF, d1mode=3, d1=0x5E, d2mode=1, dst=0x03,
             tpl=bytes([0xF0, 0x7F, 0x7F, 0x06, 0x02, 0xF7])),
        # MCU Play release -> nothing (blocked)
        rule(src=0x04, st=0x90, stmask=0xFF, d1mode=3, d1=0x5E, d2mode=2, dst=0x00, tpl=b""),
        # CC 0x49 any channel on USB -> custom sysex with value + keep original
        rule(src=0x02, st=0xB0, stmask=0xF0, d1mode=3, d1=0x49, dst=0x02, flags=0x03,
             tpl=bytes([0xF0, 0x43, 0x10, 0x4C, 0xF9, 0xF4, 0xF7])),
        # Realtime START on DIN when Stop pressed (note 0x5D)
        rule(src=0x04, st=0x90, stmask=0xFF, d1mode=3, d1=0x5D, d2mode=1, dst=0x01, tpl=b"\xFC"),
    ])
    m = r.upload(cfg)
    writes = [x for c, x in m if x[4] == 0x43]
    check("32 chunk writes acknowledged OK", len(writes) == 32 and all(x[6] == 0 for x in writes))
    ap = [x for c, x in m if x[4] == 0x44]
    check("APPLY ok", ap and ap[0][5] == 0, m[-3:])

    r.mcu_send(b"\x90\x5E\x7F"); m, d = r.take()
    check("PLAY press -> MMC on USB cable 0", (0, b"\xF0\x7F\x7F\x06\x02\xF7") in m, m)
    check("PLAY press -> MMC on DIN", d == [b"\xF0\x7F\x7F\x06\x02\xF7"], d)
    check("PLAY press original blocked", (2, b"\x90\x5E\x7F") not in m, m)
    r.mcu_send(b"\x90\x5E\x00"); m, d = r.take()
    check("PLAY release fully blocked", m == [] and d == [], (m, d))
    r.mcu_send(b"\x90\x5D\x7F"); m, d = r.take()
    check("STOP press -> FC on DIN only", d == [b"\xFC"] and m == [], (m, d))
    r.kb_send(b"\xB3\x49\x55", 0x03); m, d = r.take()
    check("CC49 ch4 -> sysex with chan+value", (0, b"\xF0\x43\x10\x4C\x03\x55\xF7") in m, m)
    check("CC49 original kept on USB", (0, b"\xB3\x49\x55") in m, m)
    check("CC49 DIN untouched", d == [b"\xB3\x49\x55"], d)
    r.kb_send(b"\x90\x40\x7F", 0x03); m, d = r.take()
    check("unrelated note unaffected", (0, b"\x90\x40\x7F") in m and d == [b"\x90\x40\x7F"], (m, d))

    print("[5] READ back")
    r.host_send(sx(0x02, b"\x00")); m, _ = r.take()
    rd = [x for c, x in m if x[4] == 0x42]
    check("chunk 0 read back equals upload", rd and unnib(rd[0][7:-1]) == cfg[:64], rd)

    print("[6] BYPASS")
    r.host_send(sx(0x06, b"\x01")); r.take()
    r.mcu_send(b"\x90\x5E\x7F"); m, d = r.take()
    check("bypass -> stock behaviour", (2, b"\x90\x5E\x7F") in m and d == [], (m, d))
    r.host_send(sx(0x06, b"\x00")); r.take()

    print("[7] TEST command")
    r.host_send(sx(0x07, bytes([0x03]) + nib(b"\xF0\x7F\x7F\x06\x09\xF7"))); m, d = r.take()
    check("TEST emits MMC PAUSE on USB+DIN", (0, b"\xF0\x7F\x7F\x06\x09\xF7") in m and d == [b"\xF0\x7F\x7F\x06\x09\xF7"], (m, d))

    print("[8] SAVE to flash + reboot")
    e.uc.mem_write(0x40022020, struct.pack("<I", 1 << 21))     # OPTR.DUAL_BANK
    r.host_send(sx(0x05)); m, _ = r.take()
    sv = [x for c, x in m if x[4] == 0x45]
    check("SAVE ok", sv and sv[0][5] == 0, (sv, getattr(e, "erased", None)))
    check("erased exactly page 0x0803C000", getattr(e, "erased", []) == [0x0803C000], getattr(e, "erased", None))
    check("flash holds config", e.read(0x0803C000, 2048) == cfg)
    check("stock presets untouched", e.read(0x0803C800, 0x3800) == b"\xFF" * 0x3800)
    check("flash relocked", e.flash_cr & 0x80000000 != 0)
    # reboot: fresh RAM, same flash
    flash = e.read(0x08000000, 0x40000)
    r2 = Rig(payload); r2.e.write(0x08000000, flash); r2.e.call(SYM["klx_init"]); r2.e.call(MIDI_INIT)
    for s in STREAMS: r2.e.call(REGISTER, USBMIDI, s)
    r2.mcu_send(b"\x90\x5E\x7F"); m, d = r2.take()
    check("after reboot rules active from flash", (0, b"\xF0\x7F\x7F\x06\x02\xF7") in m, m)

    print("[9] robustness")
    bad = bytearray(cfg); bad[20] ^= 0xFF
    r3 = Rig(payload)
    m = r3.upload(bytes(bad))
    ap = [x for c, x in m if x[4] == 0x44]
    check("corrupt config rejected on APPLY", ap and ap[0][5] == 2, ap)
    r3.mcu_send(b"\x90\x5E\x7F"); m, _ = r3.take()
    check("still stock after rejected config", (2, b"\x90\x5E\x7F") in m, m)
    r3.host_send(sx(0x03, b"\x40" + b"\x00" * 128)); m, _ = r3.take()
    check("bad chunk index -> error", any(x[4] == 0x43 and x[6] == 1 for c, x in m), m)
    r3.host_send(sx(0x33)); m, _ = r3.take()
    check("unknown command -> error reply", any(x[4] == 0x7F for c, x in m), m)
    # flood: many rule hits without flushing must not corrupt anything
    r.e.usb_tx.clear()
    for _ in range(200): r.mcu_send(b"\x90\x5E\x7F")
    m, d = r.take()
    good = [x for c, x in m if c == 0]
    check("FIFO overflow drops whole messages only", all(x == b"\xF0\x7F\x7F\x06\x02\xF7" for x in good) and len(good) > 0, (len(good), good[:3]))

    print("[10] init chains to __libc_init_array, stack depth")
    hits = []
    from emu import LIBC_INIT
    import unicorn
    r4 = Rig(payload)
    r4.e.uc.hook_add(unicorn.UC_HOOK_CODE, lambda uc, a, sz, u: hits.append(a), begin=LIBC_INIT, end=LIBC_INIT + 1)
    r4.e.call(SYM["klx_init"])
    check("klx_init calls __libc_init_array exactly once", len(hits) == 1, hits)
    depth = 0x20023F00 - min(MIN_SP)
    check(f"max stack depth of hooked paths {depth} bytes < 1024", depth < 1024, depth)

    print(f"\n{PASS} passed, {FAIL} failed")
    sys.exit(1 if FAIL else 0)


if __name__ == "__main__":
    main(sys.argv[1])
