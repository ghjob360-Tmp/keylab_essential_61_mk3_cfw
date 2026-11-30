"""
Unicorn-based harness: runs the PATCHED firmware image (stock code + KLX) on an
emulated Cortex-M0+ core and calls into it the same way the real firmware does.

Peripherals are plain RAM except the STM32G0 FLASH controller, which is
modelled enough for the stock HAL (unlock / page erase / double-word program).
Calls to the USB endpoint transmit and DIN UART sender are intercepted so the
test can see exactly what would leave the keyboard.
"""
import struct, zipfile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm_const import *

LOAD = 0x08007800
RET_MAGIC = 0x0803FFF0          # an address we never execute; used as LR sentinel
FLASH_BASE, FLASH_SIZE = 0x08000000, 0x40000
RAM_BASE, RAM_SIZE = 0x20000000, 0x24000
PERIPH_BASE, PERIPH_SIZE = 0x40000000, 0x40000
SCS_BASE = 0xE0000000

# stock addresses
USB_EP_TRANSMIT = 0x08011D1C    # HAL_PCD_EP_Transmit(pcd, ep, buf, len)
DIN_SEND = 0x0800ED58           # uart send(obj, buf, len)
STOCK_DEMUX = 0x0800C3C8
USB_EP_READY = 0x08011E0C    # returns 1 when the device is configured and IN endpoint idle
LIBC_INIT = 0x0802EA74
FLASH_R = 0x40022000


class Emu:
    def __init__(self, payload, trace=False):
        self.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        uc.mem_map(FLASH_BASE, FLASH_SIZE)
        uc.mem_write(FLASH_BASE, b"\xFF" * FLASH_SIZE)
        uc.mem_write(LOAD, payload)
        uc.mem_map(0x1FFF0000, 0x10000)                       # system memory / OTP
        uc.mem_write(0x1FFF75E0, struct.pack("<H", 256))      # FLASHSIZE = 256 KB
        uc.mem_map(RAM_BASE, RAM_SIZE)
        uc.mem_map(PERIPH_BASE, PERIPH_SIZE)
        uc.mem_map(0x50000000, 0x10000)                       # IOPORT
        uc.mem_map(SCS_BASE, 0x100000)
        self.flash_cr = 0x80000000
        self.keys = []
        self._w32(FLASH_R + 0x14, self.flash_cr)
        self.usb_tx = []          # list of bytes objects sent on the IN endpoint
        self.din_tx = []          # list of bytes objects sent to DIN
        self.demux_rx = []        # USB packets that reached the stock demux
        self.stub_libc = True
        self.trace = trace
        self.steps = 0
        uc.hook_add(UC_HOOK_CODE, self._code)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._flash_reg_write, begin=FLASH_R, end=FLASH_R + 0x100)

    # ---------------------------------------------------------------- memory
    def _w32(self, a, v): self.uc.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))
    def r32(self, a): return struct.unpack("<I", self.uc.mem_read(a, 4))[0]
    def r8(self, a): return self.uc.mem_read(a, 1)[0]
    def read(self, a, n): return bytes(self.uc.mem_read(a, n))
    def write(self, a, b): self.uc.mem_write(a, bytes(b))

    # ------------------------------------------------------- FLASH model
    def _flash_reg_write(self, uc, access, addr, size, value, user):
        off = addr - FLASH_R
        if off == 0x08:                                   # KEYR
            self.keys.append(value)
            if self.keys[-2:] == [0x45670123, 0xCDEF89AB]:
                self.flash_cr &= ~0x80000000
                self._pending_cr = self.flash_cr
        elif off == 0x14:                                 # CR
            cr = value
            if self.flash_cr & 0x80000000:                # locked: write ignored except stays locked
                cr = self.flash_cr
            if cr & 0x00010000 and cr & 0x2:              # STRT + PER: erase page
                pnb = (cr >> 3) & 0x3FF
                bker = (cr >> 13) & 1
                addr_ = FLASH_BASE + pnb * 2048 + (0x20000 if bker else 0)
                if bker and pnb >= 256: addr_ = FLASH_BASE + (pnb - 256) * 2048 + 0x20000
                self.erased = getattr(self, "erased", []) + [addr_]
                uc.mem_write(addr_, b"\xFF" * 2048)
                cr &= ~0x00010000
            self.flash_cr = cr
            # unicorn performs the write after the hook; re-assert our view next step
            self._pending_cr = cr

    # --------------------------------------------------------- code hook
    def _code(self, uc, addr, size, user):
        self.steps += 1
        if hasattr(self, "_pending_cr"):
            uc.mem_write(FLASH_R + 0x14, struct.pack("<I", self._pending_cr))
            uc.mem_write(FLASH_R + 0x10, b"\x00\x00\x00\x00")   # SR: never busy, no errors
            del self._pending_cr
        if self.trace: print(hex(addr))
        if addr == USB_EP_TRANSMIT:
            buf, ln = uc.reg_read(UC_ARM_REG_R2), uc.reg_read(UC_ARM_REG_R3)
            self.usb_tx.append(self.read(buf, ln))
            self._ret(0)
        elif addr == USB_EP_READY:
            self._ret(1)
        elif addr == DIN_SEND:
            buf, ln = uc.reg_read(UC_ARM_REG_R1), uc.reg_read(UC_ARM_REG_R2) & 0xFFFF
            self.din_tx.append(self.read(buf, ln))
            self._ret(0)
        elif addr == STOCK_DEMUX and getattr(self, "spy_demux", False):
            buf, ln = uc.reg_read(UC_ARM_REG_R1), uc.reg_read(UC_ARM_REG_R2)
            self.demux_rx.append(self.read(buf, ln))
        elif addr == LIBC_INIT and self.stub_libc:
            self._ret(0)
        elif addr == RET_MAGIC:
            uc.emu_stop()

    def _ret(self, v):
        uc = self.uc
        uc.reg_write(UC_ARM_REG_R0, v)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR) | 1)

    # ------------------------------------------------------------- calls
    def call(self, fn, *args, stack_args=(), sp=0x20023F00, limit=2_000_000):
        uc = self.uc
        regs = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3]
        for r, v in zip(regs, args): uc.reg_write(r, v & 0xFFFFFFFF)
        sp -= 8 * ((len(stack_args) + 1) // 2) * 1
        for i, v in enumerate(stack_args): self._w32(sp + 4 * i, v)
        uc.reg_write(UC_ARM_REG_SP, sp)
        uc.reg_write(UC_ARM_REG_LR, RET_MAGIC | 1)
        self.steps = 0
        uc.emu_start(fn | 1, RET_MAGIC, count=limit)
        if uc.reg_read(UC_ARM_REG_PC) != RET_MAGIC:
            raise RuntimeError(f"call {fn:#x} did not return (pc={uc.reg_read(UC_ARM_REG_PC):#x}, steps={self.steps})")
        return uc.reg_read(UC_ARM_REG_R0)


def load_payload(kle3, idx=0):
    z = zipfile.ZipFile(kle3)
    names = sorted(n for n in z.namelist() if n.endswith(".bin"))
    raw = z.read(names[idx])
    return raw[:64], raw[64:]
