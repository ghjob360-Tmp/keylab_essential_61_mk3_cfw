/*
 * Addresses inside the official Arturia KeyLab Essential mk3 firmware 1.2.1
 * (application image, load address 0x08007800). All found by static analysis;
 * see ../../docs/RE-NOTES.md for how each one was identified.
 *
 * Function pointers carry the Thumb bit (|1).
 */
#ifndef FW121_H
#define FW121_H
#include <stdint.h>

/* ---- MIDI output router (RAM table at 0x20002CDC, 7 entries {obj, push}) ---- */
#define FW_PUSH_USB_3B      0x0800B8E1u /* push 3-byte msg into USB stream queue (cable 0/2/3) */
#define FW_PUSH_MCU_3B      0x0800B92Du /* push 3-byte msg into MCU/HUI stream queue (cable 2) */
#define FW_PUSH_DIN         0x0800BB89u /* send msg to 5-pin DIN out (UART)                  */

/* ---- USB stream vtable 0x080304E8 (shared by cable 0 / 3 / 2 generic streams) ---- */
#define FW_STREAM_READ      0x0800BB1Du /* struct rd read(obj, maxlen)  (sret in r0)       */
#define FW_STREAM_ISEMPTY   0x0800BA0Du /* bool isEmpty(obj)                               */
#define FW_STREAM_CABLE_OFS 0x18        /* uint8 cable number inside stream object         */

/* ---- USB MIDI receive demux: void demux(void *self, const uint8_t *pkts, uint32 len) */
#define FW_USB_RX_DEMUX     0x0800C3C9u

/* ---- DIN UART raw byte sender: int send(void *uart, const uint8_t *buf, uint16 len) */
#define FW_DIN_SEND         0x0800ED59u
#define FW_DIN_OBJ          0x20003EF0u

/* ---- C runtime: __libc_init_array, called by Reset_Handler before main() ---- */
#define FW_LIBC_INIT_ARRAY  0x0802EA75u

/* ---- Flash driver wrappers (thin wrappers around STM32G0 HAL) ---- */
#define FW_FLASH_DRV        0x20007D3Cu
#define FW_FLASH_UNLOCK     0x0800E859u /* bool unlock(drv)                               */
#define FW_FLASH_LOCK       0x0800E867u /* bool lock(drv)                                 */
#define FW_FLASH_GETPAGE    0x0800E881u /* uint32 page(drv, addr)                         */
#define FW_FLASH_ERASE      0x0800E915u /* bool erase(drv, page, nbPages)                 */
#define FW_FLASH_PROGRAM    0x0800E945u /* bool program(drv, type, addr, uint64 data)     */
#define STM32_FLASH_CR      0x40022014u
#define STM32_FLASH_CR_LOCK 0x80000000u

/* ---- Memory used by this extension ---- */
#define KLX_CFG_FLASH_ADDR  0x0803C000u /* page 120, unused by stock firmware            */
#define KLX_CFG_SIZE        2048u

#endif
