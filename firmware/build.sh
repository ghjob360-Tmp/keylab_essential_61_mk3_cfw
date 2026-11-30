#!/bin/sh
# Build the KLX extension blob (needs arm-none-eabi-gcc).
set -e
cd "$(dirname "$0")"
mkdir -p build
arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -std=c11 \
  -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
  -ffunction-sections -fdata-sections -fno-common -Wall -Wextra -Werror \
  -nostdlib -T src/klx.ld -Wl,--gc-sections -Wl,-Map=build/klx.map \
  -Wl,--undefined=klx_init -Wl,--undefined=klx_push_usb -Wl,--undefined=klx_push_mcu \
  -Wl,--undefined=klx_push_din -Wl,--undefined=klx_stream_read \
  -Wl,--undefined=klx_stream_isempty -Wl,--undefined=klx_usb_rx \
  -o build/klx.elf src/klx.c -lgcc
arm-none-eabi-objcopy -O binary -j .text build/klx.elf build/klx.bin
arm-none-eabi-nm build/klx.elf | grep -E ' [TtBbDd] ' > build/klx.sym
arm-none-eabi-size build/klx.elf
