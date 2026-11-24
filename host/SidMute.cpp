// SPDX-License-Identifier: MIT
// See SidMute.h.
#include "SidMute.h"
// Thread-mode work: on the Teensy it runs from flash, not ITCM.
#if defined(ARDUINO) && defined(__IMXRT1062__)
#include <Arduino.h>
#else
#define FLASHMEM
#endif

FLASHMEM void SidMute::reset(const SidState &sid)
{
   applied = sid.muted;
   control[0] = control[1] = control[2] = 0;
}

FLASHMEM void SidMute::apply(SidFrame &f, const SidState &sid, uint32_t frameCycles)
{
   const uint8_t mask = sid.muted;
   for (uint16_t i = 0; i < f.writeCount; i++)
   {
      BusWrite &w = f.writes[i];
      const int8_t reg = sid.sid1Reg(w.addr);
      if (reg < 0 || reg % 7 != 4) continue;
      const uint8_t v = (uint8_t)(reg / 7);
      control[v] = w.played;
      w.value = (mask & (1 << v)) ? (uint8_t)(w.played & ~Silenced) : w.played;
   }
   for (uint8_t v = 0; v < 3; v++)
   {
      if (!((mask ^ applied) & (1 << v))) continue;
      const uint8_t value = (mask & (1 << v)) ? (uint8_t)(control[v] & ~Silenced) : control[v];
      if (!append(f, frameCycles, (uint16_t)(0xD404 + 7 * v), value, control[v])) return;   // the next frame tries again
      applied ^= (uint8_t)(1 << v);
   }
}

// The last call ends a store's length later, inside the frame: past its end it would run into
// the next frame's first call.
FLASHMEM bool SidMute::append(SidFrame &f, uint32_t frameCycles, uint16_t addr, uint8_t value, uint8_t played)
{
   if (f.writeCount == f.writeCap) return false;
   if (!f.callCount)
   {
      if (f.callCap == 0) return false;
      f.calls[f.callCount++] = SidCall{0, 0, f.writeCount, 0, 0, true};
   }
   SidCall &last = f.calls[f.callCount - 1];
   const uint32_t offset = last.count ? last.span + AfterLastWrite : 0;
   if (last.at + offset >= frameCycles) return false;
   f.writes[f.writeCount++] = BusWrite{(uint16_t)offset, addr, value, played};
   last.span = (uint16_t)offset;
   last.count++;
   f.hostWrites++;
   return true;
}
