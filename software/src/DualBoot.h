#pragma once
// Dual boot (test): Phazerville in slot 0 (0x60000000, 1 MB), LOOM in slot 1
// (0x60100000, 2 MB). Slot 0 always starts; it looks at the saved choice before
// USB or anything else is up and, for LOOM, restarts straight into slot 1.
// Flash: 0x60300000 LOOM's own files (704 KB), 0x603BF000 the choice (one
// sector), 0x603C0000 Phazerville's files (4 MB), 0x607C0000 EEPROM (shared:
// calibration, preset bus).
#ifdef DUAL_BOOT
#include <Arduino.h>

extern "C" void eepromemu_flash_write(void *addr, const void *data, uint32_t len);
extern "C" void eepromemu_flash_erase_sector(void *addr);

#ifndef SRC_GPR8
#define SRC_GPR8 (IMXRT_SRC.offset03C)
#endif

namespace DualBoot {
static constexpr uint32_t kLoomBase = 0x60100000, kLoomEnd = 0x60300000;
static constexpr uint32_t kLoomFiles = 0x60300000, kLoomFilesSize = 0xB0000;
static constexpr uint32_t kChoiceAddr = 0x603BF000;
static constexpr uint32_t kPhazerville = 0x5A485021, kLoom = 0x4D4F4F4C;  // the saved choice
// requests that survive a restart (SRC_GPR8; 5 is the crash report's, 9/10 the ROM's)
static constexpr uint32_t kGoLoom = 0x10010001, kGoMenu = 0x10010002;

inline uint32_t Choice() { return *(volatile const uint32_t *)kChoiceAddr; }

FLASHMEM __attribute__((noinline, unused)) static void SetChoice(uint32_t c) {
  if (Choice() == c) return;
  eepromemu_flash_erase_sector((void *)kChoiceAddr);
  eepromemu_flash_write((void *)kChoiceAddr, &c, sizeof(c));
}

FLASHMEM __attribute__((noinline, noreturn, unused)) static void Restart(uint32_t request) {
  SRC_GPR8 = request;
  asm volatile("dsb");
  SCB_AIRCR = 0x05FA0004;
  while (true) {}
}
}  // namespace DualBoot
#endif
