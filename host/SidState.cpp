// SPDX-License-Identifier: MIT
// See SidState.h.
#include "SidState.h"
// Thread-mode bookkeeping: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

FLASHMEM void SidState::reset(uint16_t extra2, uint16_t extra3)
{
   for (uint8_t r = 0; r < Regs; r++) { regs[r] = 0; age[r] = Never; }
   frames = 0;
   sid2 = extra2;
   sid3 = extra3;
}

FLASHMEM int8_t SidState::sid1Reg(uint16_t addr) const
{
   if ((addr & 0xFC00) != 0xD400) return -1;
   const uint16_t base = addr & 0xFFE0;
   if ((sid2 && base == sid2) || (sid3 && base == sid3)) return -1;
   const uint8_t r = addr & 0x1F;
   return r < Regs ? (int8_t)r : -1;
}

FLASHMEM void SidState::write(uint16_t addr, uint8_t value)
{
   const int8_t r = sid1Reg(addr);
   if (r < 0) return;
   regs[r] = value;
   age[r] = 0;
}

FLASHMEM void SidState::newFrame()
{
   for (uint8_t r = 0; r < Regs; r++)
      if (age[r] != Never && age[r] < Never - 1) age[r]++;
   frames++;
}
